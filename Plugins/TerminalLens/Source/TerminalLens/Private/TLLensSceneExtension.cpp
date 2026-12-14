#include "TLLensSceneExtension.h"

#include "Engine/TextureRenderTarget2D.h"
#include "TextureResource.h"
#include "GlobalShader.h"
#include "ShaderParameterStruct.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "ScreenPass.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "SceneView.h"
#include "HAL/IConsoleManager.h"

// How many blur passes run on the small lens-scene texture. Each pass widens the blur by ~1 texel.
// More passes = the sun and other tiny very bright spots spread into a soft round glow instead of 1-2 hot texels.
static TAutoConsoleVariable<int32> CVarTLLensBlurPasses(
	TEXT("r.TerminalLens.BlurPasses"), 6,
	TEXT("Number of blur passes on the TerminalLens scene texture (default 6)."),
	ECVF_RenderThreadSafe);

// Blur passes on the medium copy (r.TerminalLens.MidBlurPasses). 0 = plain ~1/4 downsample.
// Each pass widens the blur smoothly by ~1 texel of the medium target, with no sparse-tap ghosting.
static TAutoConsoleVariable<int32> CVarTLLensMidBlurPasses(
	TEXT("r.TerminalLens.MidBlurPasses"), 3,
	TEXT("Number of blur passes on the TerminalLens medium scene texture (default 3)."),
	ECVF_RenderThreadSafe);

// Brightness cap applied when the full-res scene is first read (per channel, pre-exposed units).
// The engine's SceneColor copy for translucent materials stores at most 10 (MaterialTemplate.ush:
// DecodeSceneColorForMaterialNode = pow(x, 4) * 10), so 10 makes the lens effects see the same light
// range as the old SceneColor-based blur: the sun still glows, but no longer floods the whole area.
static TAutoConsoleVariable<float> CVarTLLensMaxSceneValue(
	TEXT("r.TerminalLens.MaxSceneValue"), 10.0f,
	TEXT("Per-channel brightness cap (pre-exposed) when reading the scene for TerminalLens (default 10, 0 = no cap)."),
	ECVF_RenderThreadSafe);

// ---------------------------------------------------------------------------------------------
// Pixel shader: 4 bilinear taps = box average of the input area covered by one output pixel.
// ---------------------------------------------------------------------------------------------
class FTLLensDownsamplePS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FTLLensDownsamplePS);
	SHADER_USE_PARAMETER_STRUCT(FTLLensDownsamplePS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, InputTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, InputSampler)
		SHADER_PARAMETER(FVector2f, TapOffset)
		SHADER_PARAMETER(FVector2f, UVMin)
		SHADER_PARAMETER(FVector2f, UVMax)
		SHADER_PARAMETER(float, MaxValue)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

IMPLEMENT_GLOBAL_SHADER(FTLLensDownsamplePS, "/TerminalLens/Private/TLLensSceneDownsample.usf", "MainPS", SF_Pixel);

// ---------------------------------------------------------------------------------------------
// One pass: Input (with its view rect) -> Output (whole texture).
// TapSpread: 1 = pure box downsample, >1 = extra blur (in input pixels).
// ---------------------------------------------------------------------------------------------
static FScreenPassTexture AddLensDownsamplePass(
	FRDGBuilder& GraphBuilder,
	const FSceneView& View,
	const FScreenPassTexture& Input,
	FRDGTextureRef OutputTexture,
	float TapSpread,
	float MaxValue = 65000.0f)
{
	const FScreenPassTextureViewport InputViewport(Input);
	const FScreenPassTextureViewport OutputViewport(OutputTexture->Desc.Extent);

	const FIntPoint InExtent = Input.Texture->Desc.Extent;
	const FVector2f InTexel(1.0f / InExtent.X, 1.0f / InExtent.Y);

	// How many input pixels one output pixel covers.
	const FVector2f Ratio(
		float(InputViewport.Rect.Width()) / float(OutputViewport.Rect.Width()),
		float(InputViewport.Rect.Height()) / float(OutputViewport.Rect.Height()));

	FTLLensDownsamplePS::FParameters* Params = GraphBuilder.AllocParameters<FTLLensDownsamplePS::FParameters>();
	Params->InputTexture = Input.Texture;
	Params->InputSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
	Params->TapOffset = FVector2f(
		FMath::Max(Ratio.X * 0.25f, 0.5f) * TapSpread * InTexel.X,
		FMath::Max(Ratio.Y * 0.25f, 0.5f) * TapSpread * InTexel.Y);
	Params->UVMin = FVector2f((InputViewport.Rect.Min.X + 0.5f) * InTexel.X, (InputViewport.Rect.Min.Y + 0.5f) * InTexel.Y);
	Params->UVMax = FVector2f((InputViewport.Rect.Max.X - 0.5f) * InTexel.X, (InputViewport.Rect.Max.Y - 0.5f) * InTexel.Y);
	Params->MaxValue = MaxValue;
	Params->RenderTargets[0] = FRenderTargetBinding(OutputTexture, ERenderTargetLoadAction::ENoAction);

	TShaderMapRef<FTLLensDownsamplePS> PixelShader(GetGlobalShaderMap(View.GetFeatureLevel()));

	AddDrawScreenPass(
		GraphBuilder,
		RDG_EVENT_NAME("TL_LensSceneDownsample %dx%d", OutputViewport.Rect.Width(), OutputViewport.Rect.Height()),
		FScreenPassViewInfo(View),
		OutputViewport,
		InputViewport,
		PixelShader,
		Params);

	return FScreenPassTexture(OutputTexture);
}

static FRDGTextureRef CreateTempTexture(FRDGBuilder& GraphBuilder, FIntPoint Size, const TCHAR* Name)
{
	const FRDGTextureDesc Desc = FRDGTextureDesc::Create2D(
		Size, PF_FloatRGBA, FClearValueBinding::Black,
		TexCreate_ShaderResource | TexCreate_RenderTargetable);
	return GraphBuilder.CreateTexture(Desc, Name);
}

// ---------------------------------------------------------------------------------------------
// Extension
// ---------------------------------------------------------------------------------------------
static TSharedPtr<FTLLensSceneExtension, ESPMode::ThreadSafe> GTLLensSceneExtension;

FTLLensSceneExtension::FTLLensSceneExtension(const FAutoRegister& AutoRegister)
	: FSceneViewExtensionBase(AutoRegister)
{
}

void FTLLensSceneExtension::Create()
{
	if (!GTLLensSceneExtension.IsValid())
	{
		GTLLensSceneExtension = FSceneViewExtensions::NewExtension<FTLLensSceneExtension>();
	}
}

void FTLLensSceneExtension::Destroy()
{
	GTLLensSceneExtension.Reset();
}

void FTLLensSceneExtension::SetTarget(UTextureRenderTarget2D* InTarget)
{
	if (GTLLensSceneExtension.IsValid())
	{
		GTLLensSceneExtension->Target = InTarget;
	}
}

void FTLLensSceneExtension::SetMidTarget(UTextureRenderTarget2D* InTarget)
{
	if (GTLLensSceneExtension.IsValid())
	{
		GTLLensSceneExtension->MidTarget = InTarget;
	}
}

bool FTLLensSceneExtension::IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const
{
	return Target.IsValid() || MidTarget.IsValid();
}

void FTLLensSceneExtension::BeginRenderViewFamily(FSceneViewFamily& InViewFamily)
{
	// Game thread: hand the render target resource to the render thread.
	FTextureRenderTargetResource* Resource = Target.IsValid() ? Target->GameThread_GetRenderTargetResource() : nullptr;
	FTextureRenderTargetResource* MidResource = MidTarget.IsValid() ? MidTarget->GameThread_GetRenderTargetResource() : nullptr;
	ENQUEUE_RENDER_COMMAND(TLLensSceneSetTarget)(
		[this, Resource, MidResource](FRHICommandListImmediate&)
		{
			TargetResource_RT = Resource;
			MidTargetResource_RT = MidResource;
		});
}

void FTLLensSceneExtension::SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& InView, FPostProcessingPassDelegateArray& InOutPassCallbacks, bool bIsPassEnabled)
{
	// MotionBlur = right before bloom: HDR, after DOF and motion blur (same point Naughty Dog uses).
	// Only the game view: editor viewports and scene captures must not overwrite the target.
	if (Pass == EPostProcessingPass::MotionBlur && InView.bIsGameView && !InView.bIsSceneCapture)
	{
		InOutPassCallbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FTLLensSceneExtension::AfterMotionBlur_RenderThread));
	}
}

FScreenPassTexture FTLLensSceneExtension::AfterMotionBlur_RenderThread(FRDGBuilder& GraphBuilder, const FSceneView& View, const FPostProcessMaterialInputs& Inputs)
{
	FTextureRenderTargetResource* Resource = TargetResource_RT;
	FRHITexture* TargetRHI = Resource ? Resource->GetRenderTargetTexture().GetReference() : nullptr;
	FTextureRenderTargetResource* MidResource = MidTargetResource_RT;
	FRHITexture* MidRHI = MidResource ? MidResource->GetRenderTargetTexture().GetReference() : nullptr;

	if (TargetRHI || MidRHI)
	{
		RDG_EVENT_SCOPE(GraphBuilder, "TL_LensScene");

		FScreenPassTexture Current = FScreenPassTexture::CopyFromSlice(GraphBuilder, Inputs.GetInput(EPostProcessMaterialInput::SceneColor));

		if (Current.IsValid())
		{
			// The cap is applied only in the first pass, i.e. when the full-res scene is read.
			const float MaxSceneValue = CVarTLLensMaxSceneValue.GetValueOnRenderThread();
			float FirstPassMax = MaxSceneValue > 0.0f ? MaxSceneValue : 65000.0f;

			// Medium copy: written once, from the first ~1/4 step of the chain (or from the full frame if there is no chain).
			bool bMidDone = (MidRHI == nullptr);
			auto WriteMid = [&](const FScreenPassTexture& Source, float MaxValue)
			{
				if (!bMidDone)
				{
					FRDGTextureRef MidTexture = RegisterExternalTexture(GraphBuilder, MidRHI, TEXT("TL_LensSceneMidTarget"));
					const FIntPoint MidSize(MidRHI->GetSizeX(), MidRHI->GetSizeY());
					const int32 MidPasses = FMath::Clamp(CVarTLLensMidBlurPasses.GetValueOnRenderThread(), 0, 16);
					if (MidPasses == 0)
					{
						AddLensDownsamplePass(GraphBuilder, View, Source, MidTexture, 1.0f, MaxValue);
					}
					else
					{
						// Downsample to the medium size, then blur passes; the last one writes into the user target.
						FScreenPassTexture Mid = AddLensDownsamplePass(GraphBuilder, View, Source, CreateTempTexture(GraphBuilder, MidSize, TEXT("TL_LensSceneMidDown")), 1.0f, MaxValue);
						for (int32 PassIndex = 0; PassIndex < MidPasses - 1; ++PassIndex)
						{
							Mid = AddLensDownsamplePass(GraphBuilder, View, Mid, CreateTempTexture(GraphBuilder, MidSize, TEXT("TL_LensSceneMidBlur")), 2.0f);
						}
						AddLensDownsamplePass(GraphBuilder, View, Mid, MidTexture, 2.0f);
					}
					GraphBuilder.SetTextureAccessFinal(MidTexture, ERHIAccess::SRVMask);
					bMidDone = true;
				}
			};

			if (!TargetRHI)
			{
				// Only the medium copy is wanted: one pass from the full frame.
				WriteMid(Current, FirstPassMax);
			}
			else
			{
				const FIntPoint TargetSize(TargetRHI->GetSizeX(), TargetRHI->GetSizeY());

				// 1) Box-downsample by 4 while still bigger than 4x the target (every pixel is averaged, so a tiny sun becomes a soft blob).
				while (Current.ViewRect.Width() > TargetSize.X * 4 && Current.ViewRect.Height() > TargetSize.Y * 4)
				{
					const FIntPoint Size(FMath::Max(Current.ViewRect.Width() / 4, 1), FMath::Max(Current.ViewRect.Height() / 4, 1));
					Current = AddLensDownsamplePass(GraphBuilder, View, Current, CreateTempTexture(GraphBuilder, Size, TEXT("TL_LensSceneDown")), 1.0f, FirstPassMax);
					FirstPassMax = 65000.0f;
					WriteMid(Current, FirstPassMax); // first step (~1/4 of the screen) -> medium copy
				}
				WriteMid(Current, FirstPassMax); // no downsample step ran (tiny window)

				// 2) Last downsample to the target size.
				Current = AddLensDownsamplePass(GraphBuilder, View, Current, CreateTempTexture(GraphBuilder, TargetSize, TEXT("TL_LensSceneSmall")), 1.0f, FirstPassMax);

				// 3) Blur passes (each one averages 4 taps 1 texel away). The last one writes into the user render target.
				const int32 BlurPasses = FMath::Clamp(CVarTLLensBlurPasses.GetValueOnRenderThread(), 1, 16);
				for (int32 PassIndex = 0; PassIndex < BlurPasses - 1; ++PassIndex)
				{
					Current = AddLensDownsamplePass(GraphBuilder, View, Current, CreateTempTexture(GraphBuilder, TargetSize, TEXT("TL_LensSceneBlur")), 2.0f);
				}

				FRDGTextureRef TargetTexture = RegisterExternalTexture(GraphBuilder, TargetRHI, TEXT("TL_LensSceneTarget"));
				AddLensDownsamplePass(GraphBuilder, View, Current, TargetTexture, 2.0f);
				GraphBuilder.SetTextureAccessFinal(TargetTexture, ERHIAccess::SRVMask);
			}
		}
	}

	// We never change the image itself.
	return Inputs.ReturnUntouchedSceneColorForPostProcessing(GraphBuilder);
}
