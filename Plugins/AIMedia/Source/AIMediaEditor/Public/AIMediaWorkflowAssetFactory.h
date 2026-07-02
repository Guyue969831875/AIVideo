#pragma once

#include "CoreMinimal.h"
#include "Factories/Factory.h"
#include "AIMediaWorkflowAssetFactory.generated.h"

UCLASS()
class AIMEDIAEDITOR_API UAIMediaWorkflowAssetFactory : public UFactory
{
    GENERATED_BODY()

public:
    UAIMediaWorkflowAssetFactory();

    virtual UObject* FactoryCreateNew(UClass* Class, UObject* InParent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;
};
