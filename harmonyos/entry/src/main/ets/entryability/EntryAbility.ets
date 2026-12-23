import { AbilityConstant, UIAbility, Want } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { window } from '@kit.ArkUI';
import viewer from 'libga_fbxviewer.so';

export default class EntryAbility extends UIAbility {
  onCreate(want: Want, _launchParam: AbilityConstant.LaunchParam): void {
    const params = want?.parameters;
    const rawMode = params?.['agent_mode'];
    const rawSocket = params?.['agent_socket'];
    const agentMode = typeof rawMode === 'string' && rawMode.trim().length > 0 ? rawMode.trim() : 'dev';
    const agentSocket = typeof rawSocket === 'string' && rawSocket.trim().length > 0 ? rawSocket.trim() : 'aurora_agent';

    AppStorage.setOrCreate('viewerReady',
      viewer.initialize(
        this.context.resourceManager,
        this.context.filesDir,
        this.context.cacheDir,
        agentMode,
        agentSocket,
        () => {
          this.context.terminateSelf();
        }));
    AppStorage.setOrCreate('viewerForeground', false);
  }

  onWindowStageCreate(stage: window.WindowStage): void {
    stage.loadContent('pages/Index', (error) => {
      if (error.code) {
        hilog.error(0x0031, 'GaEngine', 'Cannot load FBXViewer page: %{public}s', error.message);
      }
    });
  }

  onForeground(): void {
    viewer.setForeground(true);
    AppStorage.setOrCreate('viewerForeground', true);
  }

  onBackground(): void {
    AppStorage.setOrCreate('viewerForeground', false);
    viewer.setForeground(false);
  }

  onDestroy(): void {
    AppStorage.setOrCreate('viewerForeground', false);
    viewer.shutdown();
  }
}
