#pragma once

#include "CoreMinimal.h"
#include "AIMediaGraphNode.h"
#include "AIMediaUtilityNode.generated.h"

UCLASS()
class AIMEDIARUNTIME_API UAIMediaUtilityNode : public UAIMediaGraphNode
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, Category = "Utility")
    EAIMediaUtilityOperation Operation = EAIMediaUtilityOperation::CacheResult;

    UPROPERTY(EditAnywhere, Category = "Utility")
    FString MetadataKey;

    UPROPERTY(EditAnywhere, Category = "Utility")
    FString MetadataValue;

    UPROPERTY(EditAnywhere, Category = "Utility|Compare", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float CompareSplit = 0.5f;

    virtual FText GetDisplayTitle() const override;
    virtual FLinearColor GetDisplayColor() const override;
    virtual bool IsRealtimeNode() const override;
    virtual void BuildPins() override;
    virtual void ConfigureFromTemplate(const FName& TemplateName) override;
};
