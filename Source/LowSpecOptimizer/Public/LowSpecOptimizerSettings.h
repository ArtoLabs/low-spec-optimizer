// Copyright (c) 2026 American Digital LLC. All Rights Reserved.
// Editor Preferences > Plugins > Low-Spec Optimizer (saved per user, per project)

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "LowSpecOptimizerSettings.generated.h"

UCLASS(Config = EditorPerProjectUserSettings, meta = (DisplayName = "Low-Spec Optimizer"))
class LOWSPECOPTIMIZER_API ULowSpecOptimizerSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }

	/** Ask "Optimize this project for your graphics card?" when the editor starts. Turns itself off once you answer Optimize or Don't Ask Again. */
	UPROPERTY(Config, EditAnywhere, Category = "Low-Spec Optimizer")
	bool bAskAtStartup = true;

	/** Shrink textures and Nanite meshes as they are imported or added to the project (Megascans, Fab, drag-and-drop...). Turned on when you click Optimize. */
	UPROPERTY(Config, EditAnywhere, Category = "Low-Spec Optimizer")
	bool bOptimizeNewAssets = false;

	/** Largest texture size kept. Bigger textures get their Maximum Texture Size set to this. The full-size source stays in the asset, so you can raise it again on any texture. */
	UPROPERTY(Config, EditAnywhere, Category = "Low-Spec Optimizer", meta = (ClampMin = "256", ClampMax = "8192"))
	int32 MaxTextureSize = 2048;

	/** Most triangles a Nanite mesh keeps. Bigger meshes get their Keep Triangle Percent lowered to fit. Meshes with see-through (masked) materials, such as leaves and grass, are left alone. */
	UPROPERTY(Config, EditAnywhere, Category = "Low-Spec Optimizer", meta = (ClampMin = "10000"))
	int32 MaxNaniteTriangles = 300000;
};
