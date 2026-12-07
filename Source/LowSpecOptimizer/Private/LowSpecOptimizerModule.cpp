// Copyright (c) 2026 American Digital LLC. All Rights Reserved.
// Low-Spec Optimizer: the start-up question, the menus, and shrinking assets as they arrive

#include "LowSpecOptimizer.h"
#include "LowSpecOptimizerSettings.h"

#include "AssetRegistry/IAssetRegistry.h"
#include "ContentBrowserMenuContexts.h"
#include "Containers/Ticker.h"
#include "Dialog/SCustomDialog.h"
#include "Editor.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/MessageDialog.h"
#include "Modules/ModuleManager.h"
#include "Styling/CoreStyle.h"
#include "ToolMenus.h"
#include "UnrealEdMisc.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "LowSpecOptimizer"

class FLowSpecOptimizerModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		// No questions or automatic changes in headless runs (cooking, commandlets, automated tests)
		if (IsRunningCommandlet() || FApp::IsUnattended() || GIsAutomationTesting || !GIsEditor)
		{
			return;
		}
		UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FLowSpecOptimizerModule::RegisterMenus));

		IAssetRegistry& Registry = IAssetRegistry::GetChecked();
		if (Registry.IsLoadingAssets())
		{
			Registry.OnFilesLoaded().AddRaw(this, &FLowSpecOptimizerModule::OnFilesLoaded);
		}
		else
		{
			OnFilesLoaded();
		}
		Registry.OnAssetAdded().AddRaw(this, &FLowSpecOptimizerModule::OnAssetAdded);
	}

	virtual void ShutdownModule() override
	{
		UToolMenus::UnRegisterStartupCallback(this);
		UToolMenus::UnregisterOwner(this);
		if (IAssetRegistry* Registry = IAssetRegistry::Get())
		{
			Registry->OnFilesLoaded().RemoveAll(this);
			Registry->OnAssetAdded().RemoveAll(this);
		}
		for (FTSTicker::FDelegateHandle* Handle : { &StartupTicker, &ImportTicker })
		{
			if (Handle->IsValid())
			{
				FTSTicker::GetCoreTicker().RemoveTicker(*Handle);
				Handle->Reset();
			}
		}
	}

private:
	bool bFilesLoaded = false;
	bool bWorking = false;
	int32 ImportRetries = 0;
	TSet<FSoftObjectPath> Pending;
	FTSTicker::FDelegateHandle StartupTicker;
	FTSTicker::FDelegateHandle ImportTicker;

	static ULowSpecOptimizerSettings* Settings() { return GetMutableDefault<ULowSpecOptimizerSettings>(); }

	/** Written to disk straight away, so a crash later can't lose the answer. */
	static void SaveSettings()
	{
		Settings()->SaveConfig();
		GConfig->Flush(false, Settings()->GetClass()->GetConfigName());
	}

	// ------------------------------------------------------------------ The start-up question

	void OnFilesLoaded()
	{
		bFilesLoaded = true;
		if (Settings()->bAskAtStartup)
		{
			// The core ticker first runs once the editor window is up
			StartupTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this](float)
			{
				StartupTicker.Reset();
				ShowOptimizeDialog(true);
				return false;
			}), 3.0f);
		}
	}

	static FString DescribeChanges(const LowSpec::FGpuInfo& Gpu, const TArray<LowSpec::FChange>& Changes)
	{
		FString Text = FString::Printf(TEXT("Graphics card: %s"), Gpu.Name.IsEmpty() ? TEXT("unknown") : *Gpu.Name);
		Text += Gpu.VideoMemoryMB > 0 ? FString::Printf(TEXT(", %.1f GB of video memory\n\n"), Gpu.VideoMemoryMB / 1024.0) : FString(TEXT(" (video memory unknown: planning for 4 GB)\n\n"));

		auto AddGroup = [&Text, &Changes](const TCHAR* Heading, bool bProjectWide)
		{
			bool bAny = false;
			for (const LowSpec::FChange& Change : Changes)
			{
				if (Change.bProjectWide == bProjectWide)
				{
					if (!bAny)
					{
						Text += FString(Heading) + TEXT("\n");
					}
					Text += FString::Printf(TEXT("      %s:  %s  →  %s%s\n"), *Change.Label.ToString(), *Change.From, *Change.To,
						Change.bNeedsRestart ? TEXT("   (after an editor restart)") : TEXT(""));
					bAny = true;
				}
			}
			if (bAny)
			{
				Text += TEXT("\n");
			}
		};
		AddGroup(TEXT("Project settings (Config/DefaultEngine.ini, for everyone who opens this project):"), true);
		AddGroup(TEXT("This editor (every project on this computer):"), false);
		if (Changes.Num() == 0)
		{
			Text += TEXT("The project and editor settings already suit this card.\n\n");
		}

		const ULowSpecOptimizerSettings* Options = GetDefault<ULowSpecOptimizerSettings>();
		Text += TEXT("Textures and meshes added to this project from now on (Megascans, Fab, imports):\n");
		Text += FString::Printf(TEXT("      Textures bigger than %d are capped at %d\n"), Options->MaxTextureSize, Options->MaxTextureSize);
		Text += FString::Printf(TEXT("      Nanite meshes keep at most %s triangles (leaves and grass are left alone)\n\n"), *FText::AsNumber(Options->MaxNaniteTriangles).ToString());
		Text += TEXT("Each asset keeps its full-size original, so you can raise these again on any asset.\n");
		Text += TEXT("Sizes: Editor Preferences > Plugins > Low-Spec Optimizer.  This question again: Tools > Low-Spec Optimizer.");
		return Text;
	}

	void ShowOptimizeDialog(bool bAtStartup)
	{
		ULowSpecOptimizerSettings* Options = Settings();
		const LowSpec::FGpuInfo Gpu = LowSpec::DetectGpu();
		if (bAtStartup && Gpu.VideoMemoryMB > 8192)
		{
			return; // plenty of video memory: nothing to ask
		}
		const TArray<LowSpec::FChange> Changes = LowSpec::PlanChanges(Gpu);
		if (bAtStartup && Changes.Num() == 0 && Options->bOptimizeNewAssets)
		{
			Options->bAskAtStartup = false; // already done
			SaveSettings();
			return;
		}

		TArray<SCustomDialog::FButton> Buttons;
		Buttons.Add(SCustomDialog::FButton(LOCTEXT("Optimize", "Optimize")).SetPrimary(true).SetFocus());
		Buttons.Add(SCustomDialog::FButton(bAtStartup ? LOCTEXT("NotNow", "Not Now") : LOCTEXT("Cancel", "Cancel")));
		if (bAtStartup)
		{
			Buttons.Add(SCustomDialog::FButton(LOCTEXT("Never", "Don't Ask Again")));
		}

		TSharedRef<SCustomDialog> Dialog = SNew(SCustomDialog)
			.Title(LOCTEXT("DialogTitle", "Low-Spec Optimizer"))
			.UseScrollBox(false)
			.Content()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 10.0f)
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 12))
					.Text(LOCTEXT("Question", "Optimize this project for your graphics card?"))
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(STextBlock)
					.Text(FText::FromString(DescribeChanges(Gpu, Changes)))
				]
			]
			.Buttons(Buttons);

		const int32 Choice = Dialog->ShowModal();
		if (Choice == 2)
		{
			Options->bAskAtStartup = false;
			SaveSettings();
			return;
		}
		if (Choice != 0)
		{
			return; // Not Now / Cancel / closed: asked again next start-up
		}

		const bool bNeedsRestart = LowSpec::ApplyChanges(Changes);
		Options->bOptimizeNewAssets = true;
		Options->bAskAtStartup = false;
		SaveSettings();
		NotifyOptimized(bNeedsRestart);
	}

	static void NotifyOptimized(bool bNeedsRestart)
	{
		FNotificationInfo Info(bNeedsRestart
			? LOCTEXT("DoneRestart", "Project optimized for your graphics card. Restart the editor to finish (some settings are only read at start-up).")
			: LOCTEXT("Done", "Project optimized for your graphics card."));
		Info.ExpireDuration = bNeedsRestart ? 20.0f : 6.0f;
		Info.bUseSuccessFailIcons = false;
		if (bNeedsRestart)
		{
			Info.ButtonDetails.Add(FNotificationButtonInfo(LOCTEXT("Restart", "Restart Now"), LOCTEXT("RestartTip", "Restart the editor (you're asked to save anything unsaved first)."),
				FSimpleDelegate::CreateLambda([]() { FUnrealEdMisc::Get().RestartEditor(true); }), SNotificationItem::CS_None));
		}
		FSlateNotificationManager::Get().AddNotification(Info);
	}

	// ------------------------------------------------------------------ Shrinking a few selected assets (like doing them by hand)

	void ShrinkSelected(const TArray<FAssetData>& Assets)
	{
		TGuardValue<bool> Guard(bWorking, true);
		ShowResult(LowSpec::OptimizeAssets(Assets, true));
	}

	static void ShowResult(const LowSpec::FAssetResult& Result)
	{
		const ULowSpecOptimizerSettings* Options = GetDefault<ULowSpecOptimizerSettings>();
		FString Text;
		if (Result.Textures + Result.Meshes == 0)
		{
			Text = TEXT("Nothing needed shrinking: every texture and Nanite mesh here already fits.");
		}
		else
		{
			Text = FString::Printf(TEXT("Capped %d texture(s) at %d and slimmed %d Nanite mesh(es) to %s triangles. The changed assets are saved."),
				Result.Textures, Options->MaxTextureSize, Result.Meshes, *FText::AsNumber(Options->MaxNaniteTriangles).ToString());
		}
		if (Result.bCancelled)
		{
			Text += TEXT("\n\nStopped before the end. Run it again to carry on (finished assets are skipped).");
		}
		if (Result.bLowMemory)
		{
			Text += TEXT("\n\nStopped early because the computer was running low on memory. Select fewer assets at a time; finished ones are skipped.");
		}
		if (Result.NotReady.Num() > 0)
		{
			Text += FString::Printf(TEXT("\n\n%d asset(s) were still being imported and were skipped."), Result.NotReady.Num());
		}
		const int32 Shown = FMath::Min(Result.Lines.Num(), 20);
		if (Shown > 0)
		{
			Text += TEXT("\n\n");
			for (int32 Index = 0; Index < Shown; ++Index)
			{
				Text += Result.Lines[Index] + TEXT("\n");
			}
			if (Result.Lines.Num() > Shown)
			{
				Text += FString::Printf(TEXT("...and %d more (Output Log, LogLowSpecOptimizer)\n"), Result.Lines.Num() - Shown);
			}
		}
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Text), LOCTEXT("ResultTitle", "Low-Spec Optimizer"));
	}

	// ------------------------------------------------------------------ Shrinking assets as they arrive

	void OnAssetAdded(const FAssetData& Asset)
	{
		if (!bFilesLoaded || bWorking || !Settings()->bOptimizeNewAssets || !LowSpec::IsCandidate(Asset))
		{
			return;
		}
		Pending.Add(Asset.GetSoftObjectPath());
		ScheduleImportCheck(3.0f); // an import adds many assets: wait until it goes quiet
	}

	void ScheduleImportCheck(float Delay)
	{
		if (ImportTicker.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(ImportTicker);
		}
		ImportTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this](float)
		{
			ImportTicker.Reset();
			ProcessPending();
			return false;
		}), Delay);
	}

	void ProcessPending()
	{
		if (GEditor && GEditor->PlayWorld)
		{
			ScheduleImportCheck(5.0f); // not while playing in the editor
			return;
		}
		TArray<FAssetData> Assets;
		const IAssetRegistry& Registry = IAssetRegistry::GetChecked();
		for (const FSoftObjectPath& Path : Pending)
		{
			const FAssetData Asset = Registry.GetAssetByObjectPath(Path);
			if (Asset.IsValid())
			{
				Assets.Add(Asset);
			}
		}
		Pending.Reset();

		LowSpec::FAssetResult Result;
		{
			TGuardValue<bool> Guard(bWorking, true);
			Result = LowSpec::OptimizeAssets(Assets, false);
		}

		// Background imports (Fab, Interchange) can add an asset before its data is in: look again shortly
		if (Result.NotReady.Num() > 0 && ++ImportRetries <= 10)
		{
			Pending.Append(Result.NotReady);
			ScheduleImportCheck(5.0f);
		}
		else
		{
			for (const FSoftObjectPath& Path : Result.NotReady)
			{
				UE_LOG(LogLowSpecOptimizer, Warning, TEXT("Gave up waiting for %s to finish importing. Right-click it > Shrink for Low Video Memory to do it by hand."), *Path.ToString());
			}
			ImportRetries = 0;
		}

		if (Result.Textures + Result.Meshes > 0)
		{
			const ULowSpecOptimizerSettings* Options = GetDefault<ULowSpecOptimizerSettings>();
			FNotificationInfo Info(FText::Format(LOCTEXT("Shrunk", "Low-Spec Optimizer: capped {0} new texture(s) at {1} and slimmed {2} Nanite mesh(es). Details in the Output Log."),
				Result.Textures, FText::FromString(FString::FromInt(Options->MaxTextureSize)), Result.Meshes));
			Info.ExpireDuration = 6.0f;
			FSlateNotificationManager::Get().AddNotification(Info);
		}
	}

	// ------------------------------------------------------------------ Menus

	void RegisterMenus()
	{
		FToolMenuOwnerScoped OwnerScoped(this);
		UToolMenus* Menus = UToolMenus::Get();
		const FText SectionLabel = LOCTEXT("Section", "Low-Spec Optimizer");

		// Tools menu
		{
			FToolMenuSection& Section = Menus->ExtendMenu(TEXT("LevelEditor.MainMenu.Tools"))->FindOrAddSection(TEXT("LowSpecOptimizer"));
			Section.Label = SectionLabel;
			Section.AddMenuEntry(TEXT("LowSpecOptimizeProject"),
				LOCTEXT("OptimizeProject", "Optimize Project for This Graphics Card..."),
				LOCTEXT("OptimizeProjectTip", "Show what would change for this graphics card (lighting, shadows, Nanite pool, scalability, new assets) and apply it."),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateLambda([this]() { ShowOptimizeDialog(false); })));
			Section.AddMenuEntry(TEXT("LowSpecAutoNew"),
				LOCTEXT("AutoNew", "Shrink New Assets Automatically"),
				LOCTEXT("AutoNewTip", "Cap textures and slim Nanite meshes as they are imported or added to the project."),
				FSlateIcon(),
				FUIAction(
					FExecuteAction::CreateLambda([]()
					{
						Settings()->bOptimizeNewAssets = !Settings()->bOptimizeNewAssets;
						SaveSettings();
					}),
					FCanExecuteAction(),
					FIsActionChecked::CreateLambda([]() { return GetDefault<ULowSpecOptimizerSettings>()->bOptimizeNewAssets; })),
				EUserInterfaceActionType::ToggleButton);
		}

		// Right-click on textures and static meshes
		for (const TCHAR* MenuName : { TEXT("ContentBrowser.AssetContextMenu.Texture2D"), TEXT("ContentBrowser.AssetContextMenu.StaticMesh") })
		{
			FToolMenuSection& Section = Menus->ExtendMenu(MenuName)->FindOrAddSection(TEXT("LowSpecOptimizer"));
			Section.Label = SectionLabel;
			Section.AddDynamicEntry(TEXT("LowSpecShrinkAssets"), FNewToolMenuSectionDelegate::CreateLambda([this](FToolMenuSection& InSection)
			{
				const UContentBrowserAssetContextMenuContext* Context = InSection.FindContext<UContentBrowserAssetContextMenuContext>();
				if (!Context || Context->SelectedAssets.Num() == 0)
				{
					return;
				}
				const TArray<FAssetData> Assets = Context->SelectedAssets;
				InSection.AddMenuEntry(TEXT("LowSpecShrinkAssetsEntry"),
					LOCTEXT("ShrinkAssets", "Shrink for Low Video Memory"),
					LOCTEXT("ShrinkAssetsTip", "Cap these textures / slim these Nanite meshes to the Low-Spec Optimizer sizes, then save them."),
					FSlateIcon(),
					FUIAction(FExecuteAction::CreateLambda([this, Assets]() { ShrinkSelected(Assets); })));
			}));
		}
	}
};

IMPLEMENT_MODULE(FLowSpecOptimizerModule, LowSpecOptimizer)

#undef LOCTEXT_NAMESPACE
