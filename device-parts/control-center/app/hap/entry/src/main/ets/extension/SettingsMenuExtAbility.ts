import UIExtensionAbility from "@ohos:app.ability.UIExtensionAbility";
import hilog from "@ohos:hilog";

export default class SettingsMenuExtAbility extends UIExtensionAbility {
  onCreate(): void {
    hilog.info(0xD148, "DijunControl", "SettingsMenuExtAbility v2.0.0 onCreate");
  }

  onSessionCreate(_want: any, session: any): void {
    try {
      if (session && typeof session.loadContent === "function") {
        session.loadContent("pages/Index");
      }
    } catch (_err) {
    }
  }

  onSessionDestroy(_session: any): void {
  }

  onDestroy(): void {
  }
}
