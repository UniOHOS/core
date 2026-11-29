import ctrlNative from "@app:com.dijun.control/entry/dijuncontrolnapi";

export interface ControlCenterState {
  perfMode: number;
  refreshMode: number;
  gpuMode: number;
  aod5s: boolean;
  forceAodOff: boolean;
  dt2w: boolean;
  gameTouch: boolean;
  edgeLevel: number;

  chargeLimit: number;
  bypass80: boolean;
  ppsUnlock: boolean;
  powerCapW: number;
  nightGuard: boolean;
  reverse10w: boolean;
  battPct: number;
  battTempDeciC: number;
  battHealthPct: number;

  hapPreset: number;
  tapPct: number;
  kbdPct: number;
  ringPct: number;
  clabDms: number;
  f0TrimHz: number;
  vocal200: boolean;
  spatialAudio: boolean;
  usbDacBp: boolean;
  torchGear: number;
  torchMa: number;

  fpBlind: boolean;
  stealthOn: boolean;
  purityMask: number;
  hotspotBand: number;
  callerId: boolean;
  callRec: boolean;
  offlineNlp: boolean;
  esimWakeSeq: number;

  ancoFreeze: boolean;
  emergSwap: boolean;
  wirelessCast: boolean;
  usbEjectSeq: number;
  usbHdc: boolean;
  wirelessDebug: boolean;
  usbNcm: boolean;
  rebootTarget: number;
}

export function defaultControlState(): ControlCenterState {
  return {
    perfMode: 1,
    refreshMode: 0,
    gpuMode: 0,
    aod5s: true,
    forceAodOff: false,
    dt2w: true,
    gameTouch: false,
    edgeLevel: 2,

    chargeLimit: 80,
    bypass80: true,
    ppsUnlock: true,
    powerCapW: 90,
    nightGuard: true,
    reverse10w: false,
    battPct: 80,
    battTempDeciC: 260,
    battHealthPct: 100,

    hapPreset: 0,
    tapPct: 52,
    kbdPct: 46,
    ringPct: 58,
    clabDms: 60,
    f0TrimHz: 0,
    vocal200: false,
    spatialAudio: true,
    usbDacBp: false,
    torchGear: 0,
    torchMa: 0,

    fpBlind: true,
    stealthOn: true,
    purityMask: 63,
    hotspotBand: 0,
    callerId: true,
    callRec: false,
    offlineNlp: true,
    esimWakeSeq: 0,

    ancoFreeze: true,
    emergSwap: false,
    wirelessCast: false,
    usbEjectSeq: 0,
    usbHdc: false,
    wirelessDebug: false,
    usbNcm: false,
    rebootTarget: 0
  };
}

export class ControlBridge {
  loadState(): ControlCenterState {
    const s = defaultControlState();
    try {
      if (ctrlNative && typeof ctrlNative.getStateJson === "function") {
        const raw = String(ctrlNative.getStateJson() || "{}");
        const p = JSON.parse(raw);
        if (p && typeof p === "object") {
          if (typeof p.perfMode === "number") s.perfMode = p.perfMode;
          if (typeof p.refreshMode === "number") s.refreshMode = p.refreshMode;
          if (typeof p.gpuMode === "number") s.gpuMode = p.gpuMode;
          if (typeof p.aod5s === "boolean") s.aod5s = p.aod5s;
          if (typeof p.forceAodOff === "boolean") s.forceAodOff = p.forceAodOff;
          if (typeof p.dt2w === "boolean") s.dt2w = p.dt2w;
          if (typeof p.gameTouch === "boolean") s.gameTouch = p.gameTouch;
          if (typeof p.edgeLevel === "number") s.edgeLevel = p.edgeLevel;

          if (typeof p.chargeLimit === "number") s.chargeLimit = p.chargeLimit;
          if (typeof p.bypass80 === "boolean") s.bypass80 = p.bypass80;
          if (typeof p.ppsUnlock === "boolean") s.ppsUnlock = p.ppsUnlock;
          if (typeof p.powerCapW === "number") s.powerCapW = p.powerCapW;
          if (typeof p.nightGuard === "boolean") s.nightGuard = p.nightGuard;
          if (typeof p.reverse10w === "boolean") s.reverse10w = p.reverse10w;
          if (typeof p.battPct === "number") s.battPct = p.battPct;
          if (typeof p.battTempDeciC === "number") s.battTempDeciC = p.battTempDeciC;
          if (typeof p.battHealthPct === "number") s.battHealthPct = p.battHealthPct;

          if (typeof p.hapPreset === "number") s.hapPreset = p.hapPreset;
          if (typeof p.tapPct === "number") s.tapPct = p.tapPct;
          if (typeof p.kbdPct === "number") s.kbdPct = p.kbdPct;
          if (typeof p.ringPct === "number") s.ringPct = p.ringPct;
          if (typeof p.clabDms === "number") s.clabDms = p.clabDms;
          if (typeof p.f0TrimHz === "number") s.f0TrimHz = p.f0TrimHz;
          if (typeof p.vocal200 === "boolean") s.vocal200 = p.vocal200;
          if (typeof p.spatialAudio === "boolean") s.spatialAudio = p.spatialAudio;
          if (typeof p.usbDacBp === "boolean") s.usbDacBp = p.usbDacBp;
          if (typeof p.torchGear === "number") s.torchGear = p.torchGear;
          if (typeof p.torchMa === "number") s.torchMa = p.torchMa;

          if (typeof p.fpBlind === "boolean") s.fpBlind = p.fpBlind;
          if (typeof p.stealthOn === "boolean") s.stealthOn = p.stealthOn;
          if (typeof p.purityMask === "number") s.purityMask = p.purityMask;
          if (typeof p.hotspotBand === "number") s.hotspotBand = p.hotspotBand;
          if (typeof p.callerId === "boolean") s.callerId = p.callerId;
          if (typeof p.callRec === "boolean") s.callRec = p.callRec;
          if (typeof p.offlineNlp === "boolean") s.offlineNlp = p.offlineNlp;
          if (typeof p.esimWakeSeq === "number") s.esimWakeSeq = p.esimWakeSeq;

          if (typeof p.ancoFreeze === "boolean") s.ancoFreeze = p.ancoFreeze;
          if (typeof p.emergSwap === "boolean") s.emergSwap = p.emergSwap;
          if (typeof p.wirelessCast === "boolean") s.wirelessCast = p.wirelessCast;
          if (typeof p.usbEjectSeq === "number") s.usbEjectSeq = p.usbEjectSeq;
          if (typeof p.usbHdc === "boolean") s.usbHdc = p.usbHdc;
          if (typeof p.wirelessDebug === "boolean") s.wirelessDebug = p.wirelessDebug;
          if (typeof p.usbNcm === "boolean") s.usbNcm = p.usbNcm;
          if (typeof p.rebootTarget === "number") s.rebootTarget = p.rebootTarget;
        }
      }
    } catch (_err) {
    }
    return s;
  }

  saveGroup1(st: ControlCenterState): boolean {
    try {
      return Boolean(ctrlNative.setGroup1(
        st.perfMode, st.refreshMode, st.gpuMode,
        st.aod5s ? 1 : 0, st.forceAodOff ? 1 : 0, st.dt2w ? 1 : 0,
        st.gameTouch ? 1 : 0, st.edgeLevel
      ));
    } catch (_e) {
      return false;
    }
  }

  saveGroup2(st: ControlCenterState): boolean {
    try {
      return Boolean(ctrlNative.setGroup2(
        st.chargeLimit, st.bypass80 ? 1 : 0, st.ppsUnlock ? 1 : 0,
        st.powerCapW, st.nightGuard ? 1 : 0, st.reverse10w ? 1 : 0
      ));
    } catch (_e) {
      return false;
    }
  }

  saveGroup3(st: ControlCenterState): boolean {
    try {
      return Boolean(ctrlNative.setGroup3(
        st.hapPreset, st.tapPct, st.kbdPct, st.ringPct,
        st.clabDms, st.f0TrimHz,
        st.vocal200 ? 1 : 0, st.spatialAudio ? 1 : 0, st.usbDacBp ? 1 : 0,
        st.torchGear
      ));
    } catch (_e) {
      return false;
    }
  }

  saveGroup4(st: ControlCenterState, wakeEsim: boolean): boolean {
    try {
      return Boolean(ctrlNative.setGroup4(
        st.fpBlind ? 1 : 0, st.stealthOn ? 1 : 0, st.purityMask,
        st.hotspotBand, st.callerId ? 1 : 0, st.callRec ? 1 : 0,
        st.offlineNlp ? 1 : 0, wakeEsim ? 1 : 0
      ));
    } catch (_e) {
      return false;
    }
  }

  saveGroup5(st: ControlCenterState, ejectUsb: boolean): boolean {
    try {
      return Boolean(ctrlNative.setGroup5(
        st.ancoFreeze ? 1 : 0, st.emergSwap ? 1 : 0,
        st.wirelessCast ? 1 : 0, ejectUsb ? 1 : 0,
        st.usbHdc ? 1 : 0, st.wirelessDebug ? 1 : 0, st.usbNcm ? 1 : 0
      ));
    } catch (_e) {
      return false;
    }
  }

  armRebootTarget(mode: number, otaPkgPath: string): boolean {
    try {
      return Boolean(ctrlNative.armRebootTarget(mode, otaPkgPath));
    } catch (_e) {
      return false;
    }
  }

  installPackage(uri: string): string {
    try {
      return String(ctrlNative.installPackage(uri) || "已提交安装请求");
    } catch (_e) {
      return "安装接口调用异常";
    }
  }
}
