/* SPDX-License-Identifier: GPL-3.0-or-later */
import QtQuick

RecordingTroubleshooterDialog {
    id: dmaBuf
    objectName: "dmaBufTestWizard"
    title: qsTr("DMA-BUF Tester")
    testMode: "dma-buf"
    steps: [
        qsTr("Select an animated window or screen in the sharing dialog."),
        qsTr("Keep it moving while Trophy tests up to 90 frames (about 3–8 seconds)."),
        qsTr("Review the delivered buffer layout and encode/decode results.")
    ]
    notes: [
        qsTr("Uses the first working H.264 hardware encoder, independently of saved settings. No audio or saved video; no uploads or saved permissions. Stop recording and Background Clips first; a new capture cancels this test."),
        qsTr("Only the layout delivered by your compositor is tested; an unobserved layout is not a failure. A clean decode is not a visual-quality or performance guarantee. EGL/GPU-copy and conversion paths are not literal zero-copy.")
    ]
    reportDetails: qsTr("Encoder: %1\nDelivered: %2 DMA-BUF / %3 shared-memory frames\nGPU-imported: %4 single-plane / %5 multi-plane\nPaths: %6 direct mapping / %7 EGL + GPU copy / %8 VA-API conversion\nAccepted / decoded: %9 / %10\nCPU fallback / encoder failures: %11 / %12")
        .arg(dmaBuf.report.encoder || qsTr("None"))
        .arg(dmaBuf.report.dmaFrames || 0).arg(dmaBuf.report.shmFrames || 0)
        .arg(dmaBuf.report.singlePlane || 0).arg(dmaBuf.report.multiPlane || 0)
        .arg(dmaBuf.report.direct || 0).arg(dmaBuf.report.egl || 0).arg(dmaBuf.report.vpp || 0)
        .arg(dmaBuf.report.accepted || 0).arg(dmaBuf.report.decoded || 0)
        .arg(dmaBuf.report.fallback || 0).arg(dmaBuf.report.dropped || 0)
}
