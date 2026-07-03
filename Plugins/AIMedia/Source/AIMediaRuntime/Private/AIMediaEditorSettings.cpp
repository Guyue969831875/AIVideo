#include "AIMediaEditorSettings.h"

UAIMediaEditorSettings::UAIMediaEditorSettings()
{
    CategoryName = TEXT("Plugins");
    SectionName = TEXT("AIMediaWorkflow");
    ComfyUIBaseUrl = TEXT("127.0.0.1:8188");
    ComfyOutputDirectory.Path = TEXT("");
    ComfyInputDirectory.Path = TEXT("");
    CacheDirectory.Path = TEXT("Saved/AIMedia/Cache");
    ExportDirectory.Path = TEXT("Saved/AIMedia/Exports");
    FFmpegExecutable.FilePath = TEXT("");
    ImageApiBaseUrl = TEXT("https://new.ailjf.cc");
    ImageApiKey = TEXT("");
    ImageApiModel = TEXT("gpt-image-2");
    ImageRequestTimeoutSeconds = 180.f;
}

FName UAIMediaEditorSettings::GetCategoryName() const
{
    return TEXT("Plugins");
}
