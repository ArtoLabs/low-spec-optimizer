// Copyright (c) 2026 American Digital LLC. All Rights Reserved.
// Low-Spec Optimizer: editor-only module

using UnrealBuildTool;

public class LowSpecOptimizer : ModuleRules
{
	public LowSpecOptimizer(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"DeveloperSettings",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"UnrealEd",
			"AssetRegistry",
			"ContentBrowser",
			"ToolMenus",
			"ToolWidgets",
			"Slate",
			"SlateCore",
			"RHI",
			"MeshDescription",
			"RenderCore",
		});
	}
}
