// Copyright (c) 2026 American Digital LLC. All Rights Reserved.
// Low-Spec Optimizer: what gets changed, and the code that changes it

#include "LowSpecOptimizer.h"
#include "LowSpecOptimizerSettings.h"

#include "AssetRegistry/IAssetRegistry.h"
#include "DynamicRHI.h"
#include "Editor.h"
#include "Engine/RendererSettings.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInterface.h"
#include "MeshDescription.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopedSlowTask.h"
#include "PackageTools.h"
#include "RHI.h"
#include "RHIStats.h"
#include "RenderingThread.h"
#include "Scalability.h"
#include "StaticMeshCompiler.h"
#include "TextureCompiler.h"
#include "UObject/UObjectIterator.h"

#define LOCTEXT_NAMESPACE "LowSpecOptimizer"

DEFINE_LOG_CATEGORY(LogLowSpecOptimizer);

namespace LowSpec
{
namespace
{
	// ------------------------------------------------------------------ Config files

	FString ProjectEngineIni()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::ProjectConfigDir() / TEXT("DefaultEngine.ini"));
	}

	/** Reads Key from [Section] of an ini file as written on disk (empty if it isn't there). */
	FString ReadIniValue(const FString& Path, const FString& Section, const FString& Key)
	{
		TArray<FString> Lines;
		FFileHelper::LoadFileToStringArray(Lines, *Path);
		bool bInSection = false;
		FString Found;
		for (const FString& Line : Lines)
		{
			const FString Trimmed = Line.TrimStartAndEnd();
			if (Trimmed.StartsWith(TEXT("[")))
			{
				bInSection = Trimmed.Equals(FString::Printf(TEXT("[%s]"), *Section), ESearchCase::IgnoreCase);
				continue;
			}
			FString LineKey, LineValue;
			if (bInSection && Trimmed.Split(TEXT("="), &LineKey, &LineValue) && LineKey.TrimEnd().Equals(Key, ESearchCase::IgnoreCase))
			{
				Found = LineValue.TrimStart(); // the last one wins, as in Unreal
			}
		}
		return Found;
	}

	/** Sets Key=Value in [Section] of an ini file, editing the text in place so comments and the rest of the file stay as they are. */
	bool WriteIniValue(const FString& Path, const FString& Section, const FString& Key, const FString& Value)
	{
		FString Text;
		FFileHelper::LoadFileToString(Text, *Path);
		const TCHAR* Eol = Text.Contains(TEXT("\r\n")) ? TEXT("\r\n") : TEXT("\n");
		TArray<FString> Lines;
		Text.ParseIntoArray(Lines, TEXT("\n"), false);
		for (FString& Line : Lines)
		{
			Line.RemoveFromEnd(TEXT("\r"));
		}

		const FString Header = FString::Printf(TEXT("[%s]"), *Section);
		const FString NewLine = Key + TEXT("=") + Value;
		int32 SectionStart = INDEX_NONE;
		int32 SectionEnd = Lines.Num();
		for (int32 Index = 0; Index < Lines.Num(); ++Index)
		{
			const FString Trimmed = Lines[Index].TrimStartAndEnd();
			if (SectionStart == INDEX_NONE)
			{
				SectionStart = Trimmed.Equals(Header, ESearchCase::IgnoreCase) ? Index : INDEX_NONE;
			}
			else if (Trimmed.StartsWith(TEXT("[")))
			{
				SectionEnd = Index;
				break;
			}
		}

		if (SectionStart == INDEX_NONE)
		{
			while (Lines.Num() > 0 && Lines.Last().TrimStartAndEnd().IsEmpty())
			{
				Lines.Pop();
			}
			Lines.Append({ FString(), Header, NewLine, FString() });
		}
		else
		{
			bool bReplaced = false;
			for (int32 Index = SectionStart + 1; Index < SectionEnd; ++Index)
			{
				FString LineKey, LineValue;
				if (Lines[Index].Split(TEXT("="), &LineKey, &LineValue) && LineKey.TrimStartAndEnd().Equals(Key, ESearchCase::IgnoreCase))
				{
					if (!bReplaced)
					{
						Lines[Index] = NewLine;
						bReplaced = true;
					}
					else
					{
						Lines.RemoveAt(Index--); // a second copy would override the first
						--SectionEnd;
					}
				}
			}
			if (!bReplaced)
			{
				int32 Insert = SectionEnd;
				while (Insert > SectionStart + 1 && Lines[Insert - 1].TrimStartAndEnd().IsEmpty())
				{
					--Insert;
				}
				Lines.Insert(NewLine, Insert);
			}
		}
		return FFileHelper::SaveStringToFile(FString::Join(Lines, Eol), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	void BackUpProjectEngineIni()
	{
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("LowSpecOptimizer") / TEXT("Backups");
		const FString Backup = Folder / FString::Printf(TEXT("DefaultEngine_%s.ini"), *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")));
		IFileManager::Get().MakeDirectory(*Folder, true);
		if (IFileManager::Get().Copy(*Backup, *ProjectEngineIni()) == COPY_OK)
		{
			UE_LOG(LogLowSpecOptimizer, Log, TEXT("Backed up DefaultEngine.ini to %s"), *Backup);
		}
	}

	/** Sets one Project Settings > Rendering value the way the settings panel does: the console variable now, DefaultEngine.ini for next time. */
	void SetRendererSetting(FName PropertyName, TFunctionRef<void(URendererSettings&)> Set)
	{
		URendererSettings* Settings = GetMutableDefault<URendererSettings>();
		FProperty* Property = URendererSettings::StaticClass()->FindPropertyByName(PropertyName);
		if (!Property)
		{
			UE_LOG(LogLowSpecOptimizer, Warning, TEXT("Renderer setting %s not found"), *PropertyName.ToString());
			return;
		}
		Settings->PreEditChange(Property);
		Set(*Settings);
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		Settings->PostEditChangeProperty(Event);
		Settings->UpdateSinglePropertyInConfigFile(Property, Settings->GetDefaultConfigFilename());
	}

	// ------------------------------------------------------------------ Scalability

	const TCHAR* QualityName(int32 Level)
	{
		switch (Level)
		{
		case 0: return TEXT("Low");
		case 1: return TEXT("Medium");
		case 2: return TEXT("High");
		case 3: return TEXT("Epic");
		default: return TEXT("Cinematic");
		}
	}

	/** Lowers every scalability group above MaxLevel to it. Returns the highest level it found. */
	int32 CapQualityLevels(Scalability::FQualityLevels& Levels, int32 MaxLevel)
	{
		int32* Groups[] = { &Levels.ViewDistanceQuality, &Levels.AntiAliasingQuality, &Levels.ShadowQuality, &Levels.GlobalIlluminationQuality,
		                    &Levels.ReflectionQuality, &Levels.PostProcessQuality, &Levels.TextureQuality, &Levels.EffectsQuality,
		                    &Levels.FoliageQuality, &Levels.ShadingQuality };
		int32 Highest = 0;
		for (int32* Group : Groups)
		{
			Highest = FMath::Max(Highest, *Group);
			*Group = FMath::Min(*Group, MaxLevel);
		}
		return Highest;
	}

	// ------------------------------------------------------------------ Assets

	enum class EOutcome { Unchanged, Changed, NotReady };

	/** Textures that hold data rather than a picture (lookup tables, Pivot Painter positions, HDR skies, UI): resizing those breaks them.
	 *  No-mipmap textures are NOT skipped: impostor atlases are often no-mipmap, can't stream, and so sit on the card at full size. */
	bool LooksLikeData(const UTexture2D& Texture)
	{
		switch (Texture.CompressionSettings)
		{
		case TC_HDR: case TC_HDR_F32: case TC_HDR_Compressed: case TC_HalfFloat: case TC_SingleFloat: case TC_VectorDisplacementmap:
			return true;
		default:
			break;
		}
		switch (Texture.LODGroup)
		{
		case TEXTUREGROUP_UI: case TEXTUREGROUP_Pixels2D: case TEXTUREGROUP_ColorLookupTable:
			return true;
		default:
			break;
		}
		return Texture.Filter == TF_Nearest;
	}

	EOutcome OptimizeTexture(UTexture2D* Texture, int32 MaxSize, FString& OutLine)
	{
		if (!Texture->Source.IsValid())
		{
			return EOutcome::NotReady; // still being imported
		}
		const int32 Width = (int32)Texture->Source.GetSizeX();
		const int32 Height = (int32)Texture->Source.GetSizeY();
		if (FMath::Max(Width, Height) <= MaxSize || (Texture->MaxTextureSize > 0 && Texture->MaxTextureSize <= MaxSize) || LooksLikeData(*Texture))
		{
			return EOutcome::Unchanged;
		}

		FProperty* Property = FindFProperty<FProperty>(UTexture::StaticClass(), GET_MEMBER_NAME_CHECKED(UTexture, MaxTextureSize));
		Texture->Modify();
		Texture->PreEditChange(Property);
		Texture->MaxTextureSize = MaxSize;
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		Texture->PostEditChangeProperty(Event);
		FTextureCompilingManager::Get().FinishCompilation({ static_cast<UTexture*>(Texture) }); // one at a time: an 8K rebuild takes a lot of memory

		OutLine = FString::Printf(TEXT("Texture %s: %dx%d, now at most %d"), *Texture->GetPathName(), Width, Height, MaxSize);
		return EOutcome::Changed;
	}

	EOutcome OptimizeMesh(UStaticMesh* Mesh, int32 MaxTriangles, FString& OutLine)
	{
		if (!Mesh->NaniteSettings.bEnabled)
		{
			return EOutcome::Unchanged;
		}
		FStaticMeshCompilingManager::Get().FinishCompilation({ Mesh });
		int32 SourceTriangles = Mesh->GetNumNaniteTriangles(); // before Keep Triangle Percent
		if (SourceTriangles <= 0)
		{
			// Nanite data not built (yet): count the source Nanite is built from
			const FMeshDescription* Source = Mesh->IsHiResMeshDescriptionValid() ? Mesh->GetHiResMeshDescription() : Mesh->GetMeshDescription(0);
			SourceTriangles = Source ? Source->Triangles().Num() : 0;
		}
		if (SourceTriangles <= 0)
		{
			return EOutcome::NotReady;
		}
		if (SourceTriangles * Mesh->NaniteSettings.KeepPercentTriangles <= MaxTriangles * 1.02f)
		{
			return EOutcome::Unchanged;
		}
		// Reducing leaf and grass cards deletes leaves, so foliage is left alone
		for (const FStaticMaterial& Slot : Mesh->GetStaticMaterials())
		{
			if (Slot.MaterialInterface && Slot.MaterialInterface->GetBlendMode() == BLEND_Masked)
			{
				UE_LOG(LogLowSpecOptimizer, Log, TEXT("Left alone (see-through material, such as leaves): %s, %d triangles"), *Mesh->GetPathName(), SourceTriangles);
				return EOutcome::Unchanged;
			}
		}

		const float Keep = FMath::Clamp(float(MaxTriangles) / float(SourceTriangles), 0.001f, 1.0f);
		FProperty* Property = FindFProperty<FProperty>(UStaticMesh::StaticClass(), GET_MEMBER_NAME_CHECKED(UStaticMesh, NaniteSettings));
		Mesh->Modify();
		Mesh->PreEditChange(Property);
		Mesh->NaniteSettings.KeepPercentTriangles = Keep;
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		Mesh->PostEditChangeProperty(Event); // rebuilds the Nanite data
		FStaticMeshCompilingManager::Get().FinishCompilation({ Mesh });

		OutLine = FString::Printf(TEXT("Nanite mesh %s: %d triangles, now keeps about %d (Keep Triangle Percent %.1f)"),
			*Mesh->GetPathName(), SourceTriangles, MaxTriangles, Keep * 100.0f);
		return EOutcome::Changed;
	}

	/** True if the asset registry already shows the asset is small enough, so it needn't be loaded. Only reliable for saved assets. */
	bool IsSmallEnough(const FAssetData& Asset, int32 MaxTextureSize, int32 MaxTriangles)
	{
		if (Asset.AssetClassPath == UTexture2D::StaticClass()->GetClassPathName())
		{
			FString Dimensions, Width, Height; // "8192x8192", the source size
			if (Asset.GetTagValue(TEXT("Dimensions"), Dimensions) && Dimensions.Split(TEXT("x"), &Width, &Height))
			{
				return FMath::Max(FCString::Atoi(*Width), FCString::Atoi(*Height)) <= MaxTextureSize;
			}
			return false;
		}
		FString Nanite, Triangles;
		if (Asset.GetTagValue(TEXT("NaniteEnabled"), Nanite) && Nanite != TEXT("True"))
		{
			return true;
		}
		const int32 Count = Asset.GetTagValue(TEXT("NaniteTriangles"), Triangles) ? FCString::Atoi(*Triangles) : 0;
		return Count > 0 && Count <= MaxTriangles; // 0: saved before its Nanite data was built, so look
	}

	bool IsProjectPackage(const UPackage* Package)
	{
		return Package != GetTransientPackage() && Package->GetName().StartsWith(TEXT("/Game/"));
	}

	/** The project's packages in memory right now. */
	TSet<const UPackage*> LoadedProjectPackages()
	{
		TSet<const UPackage*> Packages;
		for (TObjectIterator<UPackage> It; It; ++It)
		{
			if (IsProjectPackage(*It))
			{
				Packages.Add(*It);
			}
		}
		return Packages;
	}

	/** Unloads every project package loaded since Before: the asset itself and everything it dragged in with it
	 *  (a tree mesh brings its materials and their textures). Builds are finished first, and the card's memory is
	 *  handed back before the next asset loads. Unsaved packages stay. */
	void UnloadLoadedSince(const TSet<const UPackage*>& Before)
	{
		FTextureCompilingManager::Get().FinishAllCompilation();
		FStaticMeshCompilingManager::Get().FinishAllCompilation();

		TArray<UPackage*> ToUnload;
		for (TObjectIterator<UPackage> It; It; ++It)
		{
			if (IsProjectPackage(*It) && !Before.Contains(*It) && !It->IsDirty())
			{
				ToUnload.Add(*It);
			}
		}
		if (ToUnload.Num() > 0)
		{
			FText Error;
			UPackageTools::UnloadPackages(ToUnload, Error, false);
			FlushRenderingCommands(); // let the render thread actually free the GPU copies
		}
		UE_LOG(LogLowSpecOptimizer, Verbose, TEXT("Unloaded %d package(s); %.1f GB of memory free"), ToUnload.Num(),
			FPlatformMemory::GetStats().AvailablePhysical / (1024.0 * 1024.0 * 1024.0));
	}

	/** Stops a run before Linux's out-of-memory killer stops the editor: one 8K texture build alone can take ~5 GB. */
	bool IsMemoryLow()
	{
		return FPlatformMemory::GetStats().AvailablePhysical < 6ull * 1024 * 1024 * 1024;
	}
}

// ---------------------------------------------------------------------- Graphics card

FGpuInfo DetectGpu()
{
	FGpuInfo Info;
	Info.Name = GRHIAdapterName;
	if (GDynamicRHI)
	{
		FTextureMemoryStats Stats;
		RHIGetTextureMemoryStats(Stats);
		if (Stats.DedicatedVideoMemory > 0)
		{
			Info.VideoMemoryMB = Stats.DedicatedVideoMemory / (1024 * 1024);
		}
	}
	return Info;
}

// ---------------------------------------------------------------------- Project and editor settings

TArray<FChange> PlanChanges(const FGpuInfo& Gpu)
{
	const int64 VideoMB = Gpu.VideoMemoryMB > 0 ? Gpu.VideoMemoryMB : 4096; // unknown: plan for 4 GB
	const URendererSettings* Renderer = GetDefault<URendererSettings>();
	TArray<FChange> Changes;

	// Lumen, virtual shadow maps and hardware ray tracing each keep hundreds of MB of buffers on the card
	if (Renderer->DynamicGlobalIllumination == EDynamicGlobalIlluminationMethod::Lumen)
	{
		FChange& Change = Changes.AddDefaulted_GetRef();
		Change.Label = LOCTEXT("GI", "Global illumination");
		Change.From = TEXT("Lumen");
		Change.To = TEXT("Screen Space");
		Change.Apply = []()
		{
			SetRendererSetting(GET_MEMBER_NAME_CHECKED(URendererSettings, DynamicGlobalIllumination),
				[](URendererSettings& Settings) { Settings.DynamicGlobalIllumination = EDynamicGlobalIlluminationMethod::ScreenSpace; });
		};
	}
	if (Renderer->Reflections == EReflectionMethod::Lumen)
	{
		FChange& Change = Changes.AddDefaulted_GetRef();
		Change.Label = LOCTEXT("Reflections", "Reflections");
		Change.From = TEXT("Lumen");
		Change.To = TEXT("Screen Space");
		Change.Apply = []()
		{
			SetRendererSetting(GET_MEMBER_NAME_CHECKED(URendererSettings, Reflections),
				[](URendererSettings& Settings) { Settings.Reflections = EReflectionMethod::ScreenSpace; });
		};
	}
	if (Renderer->ShadowMapMethod == EShadowMapMethod::VirtualShadowMaps)
	{
		FChange& Change = Changes.AddDefaulted_GetRef();
		Change.Label = LOCTEXT("Shadows", "Shadows");
		Change.From = TEXT("Virtual Shadow Maps");
		Change.To = TEXT("Shadow Maps");
		Change.Apply = []()
		{
			SetRendererSetting(GET_MEMBER_NAME_CHECKED(URendererSettings, ShadowMapMethod),
				[](URendererSettings& Settings) { Settings.ShadowMapMethod = EShadowMapMethod::ShadowMaps; });
		};
	}
	if (Renderer->bEnableRayTracing)
	{
		FChange& Change = Changes.AddDefaulted_GetRef();
		Change.Label = LOCTEXT("RayTracing", "Hardware ray tracing");
		Change.From = TEXT("On");
		Change.To = TEXT("Off");
		Change.bNeedsRestart = true;
		Change.Apply = []()
		{
			SetRendererSetting(GET_MEMBER_NAME_CHECKED(URendererSettings, bEnableRayTracing),
				[](URendererSettings& Settings) { Settings.bEnableRayTracing = false; });
		};
	}

	// Nanite keeps a fixed geometry pool on the card (512 MB by default). Only read at start-up.
	const int32 NanitePool = VideoMB <= 4608 ? 256 : (VideoMB <= 6656 ? 384 : 0);
	if (NanitePool > 0)
	{
		const FString Pending = ReadIniValue(ProjectEngineIni(), TEXT("SystemSettings"), TEXT("r.Nanite.Streaming.StreamingPoolSize"));
		const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Nanite.Streaming.StreamingPoolSize"));
		const int32 Current = !Pending.IsEmpty() ? FCString::Atoi(*Pending) : (CVar ? CVar->GetInt() : 512);
		if (Current > NanitePool)
		{
			FChange& Change = Changes.AddDefaulted_GetRef();
			Change.Label = LOCTEXT("NanitePool", "Nanite geometry pool");
			Change.From = FString::Printf(TEXT("%d MB"), Current);
			Change.To = FString::Printf(TEXT("%d MB"), NanitePool);
			Change.bNeedsRestart = true;
			Change.Apply = [NanitePool]()
			{
				WriteIniValue(ProjectEngineIni(), TEXT("SystemSettings"), TEXT("r.Nanite.Streaming.StreamingPoolSize"), FString::FromInt(NanitePool));
			};
		}
	}

	// Editor scalability. High also sets the texture streaming pool to 800 MB (Epic: 1000), Medium to 600 MB.
	const int32 MaxQuality = VideoMB <= 3072 ? 1 : (VideoMB <= 8192 ? 2 : 3);
	{
		Scalability::FQualityLevels Levels = Scalability::GetQualityLevels();
		const int32 Highest = CapQualityLevels(Levels, MaxQuality);
		if (Highest > MaxQuality)
		{
			FChange& Change = Changes.AddDefaulted_GetRef();
			Change.Label = LOCTEXT("Scalability", "Engine scalability");
			Change.From = QualityName(Highest);
			Change.To = QualityName(MaxQuality);
			Change.bProjectWide = false;
			Change.Apply = [MaxQuality]()
			{
				Scalability::FQualityLevels Capped = Scalability::GetQualityLevels();
				CapQualityLevels(Capped, MaxQuality);
				Scalability::SetQualityLevels(Capped);
				Scalability::SaveState(GEditorSettingsIni); // what the Settings > Engine Scalability menu does
			};
		}
	}

	return Changes;
}

bool ApplyChanges(const TArray<FChange>& Changes)
{
	if (Changes.ContainsByPredicate([](const FChange& Change) { return Change.bProjectWide; }))
	{
		BackUpProjectEngineIni();
	}
	bool bNeedsRestart = false;
	for (const FChange& Change : Changes)
	{
		UE_LOG(LogLowSpecOptimizer, Log, TEXT("%s: %s -> %s"), *Change.Label.ToString(), *Change.From, *Change.To);
		if (Change.Apply)
		{
			Change.Apply();
		}
		bNeedsRestart |= Change.bNeedsRestart;
	}
	if (GEditor)
	{
		GEditor->RedrawAllViewports();
	}
	return bNeedsRestart;
}

// ---------------------------------------------------------------------- Assets

bool IsCandidate(const FAssetData& Asset)
{
	return (Asset.AssetClassPath == UTexture2D::StaticClass()->GetClassPathName() || Asset.AssetClassPath == UStaticMesh::StaticClass()->GetClassPathName())
		&& Asset.PackageName.ToString().StartsWith(TEXT("/Game/"));
}

FAssetResult OptimizeAssets(const TArray<FAssetData>& Assets, bool bFromDisk)
{
	const ULowSpecOptimizerSettings* Settings = GetDefault<ULowSpecOptimizerSettings>();
	const int32 MaxTextureSize = Settings->MaxTextureSize;
	const int32 MaxTriangles = Settings->MaxNaniteTriangles;
	FAssetResult Result;

	TArray<FAssetData> ToLoad;
	for (const FAssetData& Asset : Assets)
	{
		if (IsCandidate(Asset) && !(bFromDisk && IsSmallEnough(Asset, MaxTextureSize, MaxTriangles)))
		{
			ToLoad.Add(Asset);
		}
	}
	if (ToLoad.Num() == 0)
	{
		return Result;
	}
	// Textures first: a tree mesh loads its textures, and by then they are already small
	ToLoad.StableSort([](const FAssetData& A, const FAssetData& B)
	{
		const FTopLevelAssetPath Texture = UTexture2D::StaticClass()->GetClassPathName();
		return A.AssetClassPath == Texture && B.AssetClassPath != Texture;
	});

	FScopedSlowTask Task((float)ToLoad.Num(), LOCTEXT("Working", "Low-Spec Optimizer: shrinking textures and Nanite meshes, one at a time..."));
	Task.MakeDialogDelayed(0.5f, bFromDisk);

	// Strictly one asset at a time: load it, change it, save it, then unload it and everything it brought in
	// before touching the next. Otherwise a folder of trees and 8K textures piles up until memory runs out.
	for (const FAssetData& Asset : ToLoad)
	{
		if (Task.ShouldCancel())
		{
			Result.bCancelled = true;
			break;
		}
		if (bFromDisk && IsMemoryLow())
		{
			Result.bLowMemory = true;
			UE_LOG(LogLowSpecOptimizer, Warning, TEXT("Stopped before %s: less than 6 GB of memory free."), *Asset.GetObjectPathString());
			break;
		}
		Task.EnterProgressFrame(1.0f, FText::FromName(Asset.AssetName));

		const TSet<const UPackage*> LoadedBefore = bFromDisk ? LoadedProjectPackages() : TSet<const UPackage*>();
		UObject* Object = Asset.GetAsset();
		FString Line;
		EOutcome Outcome = EOutcome::Unchanged;
		if (UTexture2D* Texture = Cast<UTexture2D>(Object))
		{
			Outcome = OptimizeTexture(Texture, MaxTextureSize, Line);
			Result.Textures += Outcome == EOutcome::Changed ? 1 : 0;
		}
		else if (UStaticMesh* Mesh = Cast<UStaticMesh>(Object))
		{
			Outcome = OptimizeMesh(Mesh, MaxTriangles, Line);
			Result.Meshes += Outcome == EOutcome::Changed ? 1 : 0;
		}

		if (Outcome == EOutcome::NotReady)
		{
			Result.NotReady.Add(Asset.GetSoftObjectPath());
		}
		else if (Outcome == EOutcome::Changed)
		{
			UE_LOG(LogLowSpecOptimizer, Log, TEXT("%s"), *Line);
			Result.Lines.Add(Line);
			UEditorLoadingAndSavingUtils::SavePackages({ Object->GetPackage() }, true);
		}
		Object = nullptr;

		if (bFromDisk)
		{
			UnloadLoadedSince(LoadedBefore);
		}
	}
	return Result;
}
}

#undef LOCTEXT_NAMESPACE
