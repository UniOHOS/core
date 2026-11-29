import { ControlBridge } from "../model/ControlBridge";
import { getPendingInstallUri } from "../model/InstallUriBus";

declare const ViewPU: any;
declare const ObservedPropertySimplePU: any;
declare const SubscriberManager: any;
declare const Column: any;
declare const Text: any;
declare const Button: any;
declare const HorizontalAlign: any;
declare const FlexAlign: any;
declare const FontWeight: any;
declare const registerNamedRoute: any;

if (typeof ViewPU !== "undefined" && !("finalizeConstruction" in ViewPU.prototype)) {
  Reflect.set(ViewPU.prototype, "finalizeConstruction", function () {});
}

export class InstallSheet extends ViewPU {
  private bridge: ControlBridge;
  private obsList: any[];
  private __pkgUri: any;
  private __statusMsg: any;

  constructor(parent: any, params: any, elmtId: number = -1, extraInfo: any = undefined) {
    super(parent, undefined, elmtId, extraInfo);
    this.bridge = new ControlBridge();
    this.obsList = [];
    const uri = getPendingInstallUri();
    this.__pkgUri = this.mkObs(uri.length > 0 ? uri : "等待选择安装包文件");
    const initMsg = uri.length > 0
      ? this.bridge.installPackage(uri)
      : "支持鸿蒙单包、多模块应用包与安卓安装包一键智能识别安装";
    this.__statusMsg = this.mkObs(initMsg);
    this.setInitiallyProvidedValue(params);
    this.finalizeConstruction();
  }

  private mkObs(v: any): any {
    const p = new ObservedPropertySimplePU(v, this, "");
    this.obsList.push(p);
    return p;
  }

  setInitiallyProvidedValue(_params: any): void {}
  updateStateVars(_params: any): void {}

  purgeVariableDependenciesOnElmtId(rmElmtId: number): void {
    for (let i = 0; i < this.obsList.length; ++i) {
      this.obsList[i].purgeDependencyOnElmtId(rmElmtId);
    }
  }

  aboutToDisappear(): void {}

  aboutToBeDeleted(): void {
    for (let i = 0; i < this.obsList.length; ++i) {
      this.obsList[i].aboutToBeDeleted();
    }
    SubscriberManager.Get().delete(this.id__());
    this.aboutToBeDeletedInternal();
  }

  rerender(): void {
    this.updateDirtyElements();
  }

  initialRender(): void {
    this.observeComponentCreation2(() => {
      Column.create({ space: 14 });
      Column.width("100%");
      Column.height("100%");
      Column.padding(24);
      Column.backgroundColor("#F1F3F5");
      Column.justifyContent(FlexAlign.Center);
      Column.alignItems(HorizontalAlign.Center);
    }, Column);

    this.observeComponentCreation2(() => {
      Column.create({ space: 12 });
      Column.width("100%");
      Column.padding(20);
      Column.backgroundColor("#FFFFFF");
      Column.borderRadius(22);
      Column.alignItems(HorizontalAlign.Start);
    }, Column);

    this.observeComponentCreation2(() => {
      Text.create("原生一键智能安装器");
      Text.fontSize(20);
      Text.fontWeight(FontWeight.Bold);
      Text.fontColor("#182431");
    }, Text);
    Text.pop();

    this.observeComponentCreation2(() => {
      Text.create("目标文件: " + this.__pkgUri.get());
      Text.fontSize(13);
      Text.fontColor("#5A6577");
    }, Text);
    Text.pop();

    this.observeComponentCreation2(() => {
      Text.create(this.__statusMsg.get());
      Text.fontSize(14);
      Text.fontColor("#0A59F7");
    }, Text);
    Text.pop();

    this.observeComponentCreation2(() => {
      Button.createWithLabel("重新执行对齐校验与安装");
      Button.width("100%");
      Button.height(40);
      Button.fontSize(14);
      Button.fontColor("#FFFFFF");
      Button.backgroundColor("#0A59F7");
      Button.borderRadius(20);
      Button.onClick(() => {
        const cur = getPendingInstallUri();
        if (cur.length > 0) {
          this.__pkgUri.set(cur);
          this.__statusMsg.set(this.bridge.installPackage(cur));
        }
      });
    }, Button);
    Button.pop();

    Column.pop();
    Column.pop();
  }
}

registerNamedRoute(() => new InstallSheet(undefined, {}), "", {
  bundleName: "com.dijun.control",
  moduleName: "entry",
  pagePath: "pages/InstallSheet",
  pageFullPath: "entry/src/main/ets/pages/InstallSheet",
  integratedHsp: "false",
  moduleType: "followWithHap"
});
