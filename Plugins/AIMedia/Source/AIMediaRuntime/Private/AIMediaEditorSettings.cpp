#include "AIMediaEditorSettings.h"

UAIMediaEditorSettings::UAIMediaEditorSettings()
{
    CategoryName = TEXT("Plugins");
    SectionName = TEXT("AIMediaWorkflow");
    ComfyUIBaseUrl = TEXT("http://127.0.0.1:8188");
    ComfyOutputDirectory.Path = TEXT("");
    CacheDirectory.Path = TEXT("Saved/AIMedia/Cache");
    ExportDirectory.Path = TEXT("Saved/AIMedia/Exports");
    FFmpegExecutable.FilePath = TEXT("");
}

FName UAIMediaEditorSettings::GetCategoryName() const
{
    return TEXT("Plugins");
}
