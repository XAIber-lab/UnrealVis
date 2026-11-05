// Fill out your copyright notice in the Description page of Project Settings.

using UnrealBuildTool;

public class UnrealVis : ModuleRules
{
	public UnrealVis(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

        // Every .cpp compiles on its own. The measurement runners (AblationRunner, BandAllocationRunner,
        // SplatSweep, ABMeasureRunner) each keep helpers with the same names in anonymous namespaces
        // (Run, Median, BeginSettle, TickSettle, ...), which is correct C++ and a redefinition the moment
        // the unity build pastes two of them into one TU. Which files share a blob depends on the file
        // list, so adding any .cpp could break a build that passed: it broke the Shipping package on
        // 2 Oct and the editor build on 5 Oct, when StartGallery.cpp shifted the blob boundaries.
        bUseUnity = false;
	
		PublicDependencyModuleNames.AddRange(new string[] { 
            "Core", 
            "CoreUObject", 
            "Engine", 
            "InputCore" , 
            "UMG", 
            "Slate", 
            "SlateCore",
            "RenderCore",
            "RHI",
            "Json",
            "JsonUtilities",
            "HTTP"
        });

        if (Target.Platform == UnrealTargetPlatform.Win64)
        {
            // Dice al linker di usare la libreria di sistema per le performance
            PublicSystemLibraries.Add("pdh.lib");
        }

        // Uncomment if you are using online features
        // PrivateDependencyModuleNames.Add("OnlineSubsystem");

        // Point-cloud regime: per-point visibility is how the whisker band becomes
        // a measurable optimization (LidarBandFilter.cpp).
        PrivateDependencyModuleNames.AddRange(new string[] { "LidarPointCloudRuntime" });

        // Files the app reads from disk at runtime, not from the .pak. The cook only stages assets, so
        // without these the package had no Data/ folder at all: the molecular list (FL_UnrealVis.GetFiles
        // on <Project>/Data/Molecular) came up empty, and LoadMolecular had nothing to parse. They land at
        // UnrealVis/Data/... next to the .pak, which is where FPaths::ProjectDir() points in a package.
        // 8b0x-parts holds the first half of the ribosome bundle: off the list, but loaded with it (README
        // there). UBT's * matches into subfolders, so unused/ is staged too (1 MB): harmless, because the
        // list reads only the top level of Data/Molecular. Verified in the 5 Oct Shipping package.
        RuntimeDependencies.Add("$(ProjectDir)/Data/Molecular/*.pdb", StagedFileType.NonUFS);
        RuntimeDependencies.Add("$(ProjectDir)/Data/Molecular/8b0x-parts/*.pdb", StagedFileType.NonUFS);
        // The main-menu slideshow (StartGallery.cpp), decoded at runtime.
        RuntimeDependencies.Add("$(ProjectDir)/Data/Gallery/*.jpg", StagedFileType.NonUFS);

        // Editor only, and only so a measurement run can suspend the editor's own power saving.
        // With bThrottleCPUWhenNotForeground left at its default the editor STOPS RENDERING whenever
        // its window loses focus (EditorEngine.cpp:1552), which pauses an ablation instead of slowing
        // it: the sweep advances only while someone is watching it. Epic's own automation clears the
        // same flag for the same reason (AutomationEditorCommon.cpp:1233).
        if (Target.bBuildEditor)
        {
            PrivateDependencyModuleNames.Add("UnrealEd");
            // UIFixCommandlet.cpp: fixes UI text and wiring in Blueprints through the editor's own
            // load/compile/save, so an asset defect can be closed without opening the editor.
            PrivateDependencyModuleNames.AddRange(new string[] { "BlueprintGraph", "Kismet", "UMGEditor" });
        }

        // To include OnlineSubsystemSteam, add it to the plugins section in your uproject file with the Enabled attribute set to true
    }
}
