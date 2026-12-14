#pragma once

#include "CoreMinimal.h"
#include "SceneViewExtension.h"

class UTextureRenderTarget2D;
class FTextureRenderTargetResource;

/** Writes a small blurred copy of the game frame into a render target every frame. */
class FTLLensSceneExtension : public FSceneViewExtensionBase
{
public:
	FTLLensSceneExtension(const FAutoRegister& AutoRegister);

	static void Create();
	static void Destroy();
	static void SetTarget(UTextureRenderTarget2D* InTarget);
	static void SetMidTarget(UTextureRenderTarget2D* InTarget);

	// ISceneViewExtension
	virtual void BeginRenderViewFamily(FSceneViewFamily& InViewFamily) override;
	virtual void SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& InView, FPostProcessingPassDelegateArray& InOutPassCallbacks, bool bIsPassEnabled) override;

protected:
	virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const override;

private:
	FScreenPassTexture AfterMotionBlur_RenderThread(FRDGBuilder& GraphBuilder, const FSceneView& View, const FPostProcessMaterialInputs& Inputs);

	// Game thread
	TWeakObjectPtr<UTextureRenderTarget2D> Target;
	TWeakObjectPtr<UTextureRenderTarget2D> MidTarget; // medium-blur copy (~1/4 of the screen), e.g. for the low-health effect

	// Render thread
	FTextureRenderTargetResource* TargetResource_RT = nullptr;
	FTextureRenderTargetResource* MidTargetResource_RT = nullptr;
};
