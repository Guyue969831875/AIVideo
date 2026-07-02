#pragma once

#include "AssetTypeActions_Base.h"

class FAIMediaWorkflowAssetTypeActions final : public FAssetTypeActions_Base
{
public:
    virtual FText GetName() const override;
    virtual FColor GetTypeColor() const override;
    virtual UClass* GetSupportedClass() const override;
    virtual uint32 GetCategories() override;
    virtual void OpenAssetEditor(const TArray<UObject*>& InObjects, TSharedPtr<class IToolkitHost> EditWithinLevelEditor) override;

    explicit FAIMediaWorkflowAssetTypeActions(EAssetTypeCategories::Type InCategory);

private:
    EAssetTypeCategories::Type Category;
};
