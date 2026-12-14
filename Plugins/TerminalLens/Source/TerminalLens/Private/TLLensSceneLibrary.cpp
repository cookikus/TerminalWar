#include "TLLensSceneLibrary.h"
#include "TLLensSceneExtension.h"

void UTLLensSceneLibrary::SetLensSceneTarget(UTextureRenderTarget2D* Target)
{
	FTLLensSceneExtension::SetTarget(Target);
}

void UTLLensSceneLibrary::SetLensSceneMidTarget(UTextureRenderTarget2D* Target)
{
	FTLLensSceneExtension::SetMidTarget(Target);
}
