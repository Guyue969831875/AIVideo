using UnrealBuildTool;

public class AIMediaRuntime : ModuleRules
{
    public AIMediaRuntime(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

        PublicDependencyModuleNames.AddRange(
            new[]
            {
                "Core",
                "CoreUObject",
                "DeveloperSettings",
                "Engine",
                "SlateCore",
                "MovieScene",
                "LevelSequence",
                "MovieRenderPipelineCore",
                "Json",
                "JsonUtilities",
                "HTTP"
            });
    }
}
