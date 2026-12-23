// nn::irsensor at the API level: the right Joy-Con's infrared camera. No controller on a PC has one, so every camera
// reports itself unsupported, which is what a Pro Controller does on the console, and no image ever arrives.
#include <nx/runtime.h>

namespace nx {
namespace {

constexpr uint32_t kUnavailable = (110u << 9) | 205u;  // irsensor (module 205): the camera is not available
constexpr uint32_t kCameraUnsupported = 1;             // IrCameraStatus: Available, Unsupported, Unconnected

void nothing(CPU& c) { c.x[0] = 0; }
void GetIrCameraHandle(CPU& c) { c.x[0] = ld<uint32_t>(c.x[0]); }  // (const NpadIdType&) -> {u32}: the id itself
void GetIrCameraStatus(CPU& c) { c.x[0] = kCameraUnsupported; }
void unavailable(CPU& c) { c.x[0] = kUnavailable; }
void no_states(CPU& c) {  // (State* out, int* count, ...) -> Result
    if (c.x[1]) st<int32_t>(c.x[1], 0);
    c.x[0] = kUnavailable;
}

}  // namespace

NX_HLE("_ZN2nn8irsensor17GetIrCameraHandleERKj", GetIrCameraHandle);
NX_HLE("_ZN2nn8irsensor17GetIrCameraStatusERKNS0_14IrCameraHandleE", GetIrCameraStatus);
NX_HLE("_ZN2nn8irsensor10InitializeERKNS0_14IrCameraHandleE", nothing);
NX_HLE("_ZN2nn8irsensor8FinalizeERKNS0_14IrCameraHandleE", nothing);
NX_HLE("_ZN2nn8irsensor23StopImageProcessorAsyncERKNS0_14IrCameraHandleE", nothing);
NX_HLE("_ZN2nn8irsensor18RunMomentProcessorERKNS0_14IrCameraHandleERKNS0_21MomentProcessorConfigE", nothing);
NX_HLE("_ZN2nn8irsensor22RunClusteringProcessorERKNS0_14IrCameraHandleERKNS0_25ClusteringProcessorConfigE", nothing);
NX_HLE("_ZN2nn8irsensor25RunImageTransferProcessorERKNS0_14IrCameraHandleERKNS0_28ImageTransferProcessorConfigEPvm", nothing);
NX_HLE("_ZN2nn8irsensor25RunImageTransferProcessorERKNS0_14IrCameraHandleERKNS0_30ImageTransferProcessorExConfigEPvm", nothing);
NX_HLE("_ZN2nn8irsensor15RunHandAnalysisERKNS0_14IrCameraHandleERKNS0_18HandAnalysisConfigE", unavailable);
NX_HLE("_ZN2nn8irsensor24GetMomentProcessorStatesEPNS0_20MomentProcessorStateEPiiRKNS0_14IrCameraHandleE", no_states);
NX_HLE("_ZN2nn8irsensor28GetClusteringProcessorStatesEPNS0_24ClusteringProcessorStateEPiiRKNS0_14IrCameraHandleE", no_states);
NX_HLE("_ZN2nn8irsensor25GetHandAnalysisImageStateEPNS0_22HandAnalysisImageStateEPiilRKNS0_14IrCameraHandleE", no_states);
NX_HLE("_ZN2nn8irsensor30GetHandAnalysisSilhouetteStateEPNS0_27HandAnalysisSilhouetteStateEPiilRKNS0_14IrCameraHandleE", no_states);
NX_HLE("_ZN2nn8irsensor30GetImageTransferProcessorStateEPNS0_27ImageTransferProcessorStateEPvmRKNS0_14IrCameraHandleE", unavailable);

}  // namespace nx
