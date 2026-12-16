import { UIAbility } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { window } from '@kit.ArkUI';
import viewer from 'libga_fbxviewer.so';

export default class EntryAbility extends UIAbility {
  onCreate(): void {
    AppStorage.setOrCreate('viewerReady',
      viewer.initialize(this.context.resourceManager, this.context.filesDir, this.context.cacheDir));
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
