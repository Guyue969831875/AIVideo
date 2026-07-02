using UnrealBuildTool;

public class AIMediaEditor : ModuleRules
{
    public AIMediaEditor(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

        PublicDependencyModuleNames.AddRange(
            new[]
            {
                "Core",
                "CoreUObject",
                "Engine",
                "Slate",
                "SlateCore",
                "AIMediaRuntime"
            });

        PrivateDependencyModuleNames.AddRange(
            new[]
            {
                "AssetTools",
                "ApplicationCore",
                "ContentBrowser",
                "EditorFramework",
                "EditorSubsystem",
                "GraphEditor",
                "HTTP",
                "InputCore",
                "Json",
                "JsonUtilities",
                "Kismet",
                "KismetWidgets",
                "LevelSequence",
                "LevelEditor",
                "MediaAssets",
                "MovieRenderPipelineCore",
                "MovieRenderPipelineEditor",
                "MovieRenderPipelineRenderPasses",
                "Projects",
                "PropertyEditor",
                "ToolMenus",
                "UnrealEd"
            });
    }
}
