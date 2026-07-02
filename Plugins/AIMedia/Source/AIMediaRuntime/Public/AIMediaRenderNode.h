#pragma once

#include "CoreMinimal.h"
#include "AIMediaGraphNode.h"
#include "AIMediaRenderNode.generated.h"

UCLASS(Abstract)
class AIMEDIARUNTIME_API UAIMediaRenderNodeBase : public UAIMediaGraphNode
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, Category = "Render")
    FAIMediaRenderNodeSettings RenderSettings;

    virtual FLinearColor GetDisplayColor() const override;
};

UCLASS()
class AIMEDIARUNTIME_API UAIMediaRenderStillNode : public UAIMediaRenderNodeBase
{
    GENERATED_BODY()

public:
    UAIMediaRenderStillNode();

    virtual FText GetDisplayTitle() const override;
    virtual void BuildPins() override;
};

UCLASS()
class AIMEDIARUNTIME_API UAIMediaRenderSequenceNode : public UAIMediaRenderNodeBase
{
    GENERATED_BODY()

public:
    UAIMediaRenderSequenceNode();

    virtual FText GetDisplayTitle() const override;
    virtual void BuildPins() override;
};
