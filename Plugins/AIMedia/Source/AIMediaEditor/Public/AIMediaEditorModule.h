#pragma once

#include "Modules/ModuleManager.h"

class FAssetTypeActions_Base;
struct FGraphPanelNodeFactory;

class FAIMediaEditorModule final : public IModuleInterface
{
public:
    virtual void StartupModule() override;
    virtual void ShutdownModule() override;

private:
    void RegisterSettings();
    void UnregisterSettings();

    TSharedPtr<FAssetTypeActions_Base> WorkflowAssetTypeActions;
    TSharedPtr<FGraphPanelNodeFactory> NodeFactory;
};
