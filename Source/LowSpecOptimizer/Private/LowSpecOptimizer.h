// Copyright (c) 2026 American Digital LLC. All Rights Reserved.
// Low-Spec Optimizer: what gets changed, and the code that changes it

#pragma once

#include "CoreMinimal.h"
#include "AssetRegistry/AssetData.h"

DECLARE_LOG_CATEGORY_EXTERN(LogLowSpecOptimizer, Log, All);

namespace LowSpec
{
	struct FGpuInfo
	{
		FString Name;
		int64 VideoMemoryMB = 0; // 0 if the RHI couldn't tell
	};

	FGpuInfo DetectGpu();

	/** One project or editor setting that would change: shown in the dialog, then applied. */
	struct FChange
	{
		FText Label;
		FString From;
		FString To;
		bool bProjectWide = true;   // false: this editor only (every project on this computer)
		bool bNeedsRestart = false;
		TFunction<void()> Apply;
	};

	/** The settings that would change on this card. Settings that already fit are left out. */
	TArray<FChange> PlanChanges(const FGpuInfo& Gpu);

	/** Applies the changes (Config/DefaultEngine.ini is backed up first). True if any needs an editor restart. */
	bool ApplyChanges(const TArray<FChange>& Changes);

	struct FAssetResult
	{
		int32 Textures = 0;
		int32 Meshes = 0;
		TArray<FString> Lines;              // one per changed asset
		TArray<FSoftObjectPath> NotReady;   // still being imported: try again later
		bool bCancelled = false;
		bool bLowMemory = false;            // stopped early so the editor doesn't run out of memory
	};

	/** Caps big textures and slims big Nanite meshes among Assets, then saves them. Only /Game content is touched.
	 *  bFromDisk: the assets are already saved (a right-click selection), so their size tags can be trusted to skip small
	 *  ones without loading them, and each asset is unloaded (with everything it loaded) before the next.
	 *  Meant for a handful of assets at a time, as they arrive: there is deliberately no whole-project pass. */
	FAssetResult OptimizeAssets(const TArray<FAssetData>& Assets, bool bFromDisk);

	bool IsCandidate(const FAssetData& Asset);
}
