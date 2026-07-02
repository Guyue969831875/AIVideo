#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "AIMediaEditorSettings.generated.h"

UCLASS(Config = EditorPerProjectUserSettings, DefaultConfig, meta = (DisplayName = "AI Media Workflow"))
class AIMEDIARUNTIME_API UAIMediaEditorSettings : public UDeveloperSettings
{
    GENERATED_BODY()

public:
    UAIMediaEditorSettings();

    virtual FName GetCategoryName() const override;

    UPROPERTY(Config, EditAnywhere, Category = "ComfyUI")
    FString ComfyUIBaseUrl;

    UPROPERTY(Config, EditAnywhere, Category = "ComfyUI", meta = (RelativeToGameDir))
    FDirectoryPath ComfyOutputDirectory;

    UPROPERTY(Config, EditAnywhere, Category = "ComfyUI", meta = (RelativeToGameDir))
    FDirectoryPath ComfyInputDirectory;

    UPROPERTY(Config, EditAnywhere, Category = "Execution", meta = (RelativeToGameDir))
    FDirectoryPath CacheDirectory;

    UPROPERTY(Config, EditAnywhere, Category = "Execution", meta = (RelativeToGameDir))
    FDirectoryPath ExportDirectory;

    UPROPERTY(Config, EditAnywhere, Category = "Execution", meta = (FilePathFilter = "Executable files|*.exe"))
    FFilePath FFmpegExecutable;

    UPROPERTY(Config, EditAnywhere, Category = "Execution", meta = (ClampMin = "0.1", UIMin = "0.1"))
    float PollingIntervalSeconds = 0.5f;
};
