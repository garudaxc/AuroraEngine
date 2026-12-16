import { displaySync } from '@kit.ArkGraphics2D';
import viewer from 'libga_fbxviewer.so';

class ViewerSurface extends XComponentController {
  created: (id: string) => void = () => {};
  resized: (id: string, rect: SurfaceRect) => void = () => {};
  destroyed: (id: string) => void = () => {};

  onSurfaceCreated(surfaceId: string): void {
    this.created(surfaceId);
  }

  onSurfaceChanged(surfaceId: string, rect: SurfaceRect): void {
    this.resized(surfaceId, rect);
  }

  onSurfaceDestroyed(surfaceId: string): void {
    this.destroyed(surfaceId);
  }
}

@Entry
@Component
struct Index {
  @StorageLink('viewerForeground') @Watch('updateFrames') foreground: boolean = false;
  @StorageLink('viewerReady') ready: boolean = false;
  @State private surfaceFailed: boolean = false;
  private controller: ViewerSurface = new ViewerSurface();
  private clock: displaySync.DisplaySync = displaySync.create();
  private surfaceId: string = '';
  private sized: boolean = false;
  private ticking: boolean = false;

  aboutToAppear(): void {
    this.clock.on('frame', () => viewer.requestFrame());
    this.controller.created = (id: string): void => {
      this.surfaceId = id;
      this.sized = false;
      this.updateFrames();
      viewer.surfaceCreated(BigInt(id));
    };
    this.controller.resized = (id: string, rect: SurfaceRect): void => {
      if (id !== this.surfaceId) {
        return;
      }
      const width = rect.surfaceWidth ?? 0;
      const height = rect.surfaceHeight ?? 0;
      const density = this.getUIContext().vp2px(1);
      const accepted = viewer.surfaceChanged(BigInt(id), width, height, density);
      this.surfaceFailed = width > 0 && height > 0 && !accepted;
      this.sized = width > 0 && height > 0 && accepted;
      this.updateFrames();
    };
    this.controller.destroyed = (id: string): void => {
      if (id === this.surfaceId) {
        this.surfaceId = '';
        this.sized = false;
        this.updateFrames();
      }
      viewer.surfaceDestroyed(BigInt(id));
    };
  }

  aboutToDisappear(): void {
    this.sized = false;
    this.updateFrames();
    this.clock.off('frame');
  }

  private updateFrames(): void {
    const shouldTick = this.foreground && this.sized;
    if (this.ticking === shouldTick) {
      return;
    }
    this.ticking = shouldTick;
    if (shouldTick) {
      this.clock.start();
    } else {
      this.clock.stop();
    }
  }

  private forwardTouch(event: TouchEvent): void {
    let action: number;
    switch (event.type) {
      case TouchType.Down: action = 0; break;
      case TouchType.Move: action = 1; break;
      case TouchType.Up: action = 2; break;
      case TouchType.Cancel: action = 3; break;
      default: return;
    }
    const points = event.type === TouchType.Move ? event.touches : event.changedTouches;
    const context = this.getUIContext();
    for (const point of points) {
      viewer.touch(action, point.id, context.vp2px(point.x), context.vp2px(point.y));
    }
  }

  build() {
    Stack() {
      if (this.ready) {
        XComponent({ id: 'fbx', type: XComponentType.SURFACE, controller: this.controller })
          .width('100%')
          .height('100%')
          .onTouch((event: TouchEvent) => this.forwardTouch(event))
      }
      if (!this.ready || this.surfaceFailed) {
        Text('FBXViewer failed to initialize. See the GaEngine log.')
          .fontColor(Color.White)
          .padding(16)
      }
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#142538')
  }
}
