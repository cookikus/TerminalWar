#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "TLLensSceneLibrary.generated.h"

class UTextureRenderTarget2D;

/**
 * Blueprint entry point.
 * Every frame (after motion blur, before bloom/tonemapper) the current scene color is
 * box-downsampled and slightly blurred into the given render target.
 * Materials (lens blood and lens rain particles) sample that render target as a small blurred copy of the frame.
 * Pass None to stop the effect (zero cost when no target is set).
 */
UCLASS()
class TERMINALLENS_API UTLLensSceneLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "TerminalLens")
	static void SetLensSceneTarget(UTextureRenderTarget2D* Target);
};
