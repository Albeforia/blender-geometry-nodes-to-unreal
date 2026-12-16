using UnrealBuildTool;

public class GeometryNodesBridgePCG : ModuleRules
{
    public GeometryNodesBridgePCG(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PrivateDependencyModuleNames.AddRange(new[]
        {
            "Core", "CoreUObject", "Engine", "PCG", "GeometryNodesBridgeRuntime"
        });
    }
}
