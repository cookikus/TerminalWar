#include "Modules/ModuleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "ShaderCore.h"
#include "TLLensSceneExtension.h"

// Must match the plugin's .uplugin file name (without extension).
static const TCHAR* GPluginName = TEXT("TerminalLens");

class FTerminalLensModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		// Shader folder of the plugin: <Plugin>/Shaders -> "/TerminalLens"
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(GPluginName);
		if (Plugin.IsValid())
		{
			AddShaderSourceDirectoryMapping(TEXT("/TerminalLens"), FPaths::Combine(Plugin->GetBaseDir(), TEXT("Shaders")));
		}

		// The scene view extension can only be created once the engine exists.
		PostEngineInitHandle = FCoreDelegates::OnPostEngineInit.AddLambda([]()
		{
			FTLLensSceneExtension::Create();
		});
	}

	virtual void ShutdownModule() override
	{
		FCoreDelegates::OnPostEngineInit.Remove(PostEngineInitHandle);
		FTLLensSceneExtension::Destroy();
	}

private:
	FDelegateHandle PostEngineInitHandle;
};

IMPLEMENT_MODULE(FTerminalLensModule, TerminalLens)
