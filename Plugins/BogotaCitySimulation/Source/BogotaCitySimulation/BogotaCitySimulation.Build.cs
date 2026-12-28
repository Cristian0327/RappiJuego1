using UnrealBuildTool;
public class BogotaCitySimulation : ModuleRules {
 public BogotaCitySimulation(ReadOnlyTargetRules Target) : base(Target) {
  PCHUsage = PCHUsageMode.NoPCHs;
  PrivateDependencyModuleNames.AddRange(new[]{"Core","CoreUObject","Engine","InputCore"});
  PrivateIncludePaths.Add(System.IO.Path.Combine(ModuleDirectory,"../../../..","CitySimulation"));
  RuntimeDependencies.Add("$(ProjectDir)/CitySimulation/Network.csv",StagedFileType.UFS);
 }
}

