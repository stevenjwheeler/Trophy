/* SPDX-License-Identifier: GPL-3.0-or-later */
pragma ComponentBehavior: Bound
import "../styles"
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

TrophyDialog {
    id: wizard
    required property var steps
    required property string testMode
    property var tester: null
    property var diagnostics: null
    property var readChecks: null
    property var refreshChecks: null
    property var notes: []
    property string reportDetails: report.details || ""
    property var checks: []
    property bool started: false
    property bool waitingForChecks: false
    readonly property bool running: tester !== null && tester.busy && tester.testMode === testMode
    readonly property bool readyForAudio: running && tester.audioReady
    readonly property var report: tester !== null && tester.testMode === testMode ? tester.result : ({})
    readonly property bool finished: started && !running && !waitingForChecks && !!report.status
    readonly property string statusLabel: {
        switch (report.status) {
        case "passed": return qsTr("Passed");
        case "warning": return qsTr("Check");
        case "failed": return qsTr("Failed");
        case "fallback": return qsTr("Fallback");
        case "cancelled": return qsTr("Cancelled");
        default: return qsTr("Not verified");
        }
    }
    readonly property color statusColor: {
        switch (report.status) {
        case "passed": return Theme.successColor;
        case "warning":
        case "fallback": return Theme.warningColor;
        case "failed": return Theme.errorColor;
        default: return Theme.textSecondaryColor;
        }
    }

    width: Math.min(600, parent ? parent.width - Theme.spacingLarge * 2 : 600)
    padding: Theme.spacingLarge
    implicitHeight: Math.min(body.implicitHeight + topPadding + bottomPadding,
                             parent ? parent.height - Theme.spacingLarge * 2 : 800)
    closePolicy: Popup.CloseOnEscape

    function completeChecks() {
        if (!started || !waitingForChecks || running || !report.status)
            return;
        if (diagnostics !== null && diagnostics.recordingChecksPending(testMode))
            return;
        checks = readChecks();
        waitingForChecks = false;
    }

    function begin() {
        checks = [];
        started = true;
        scrollToTop();
        tester.startGuided(testMode);
        if (refreshChecks !== null) {
            waitingForChecks = true;
            refreshChecks();
            completeChecks();
        }
    }

    function scrollToTop() {
        const viewport = scroll.contentItem as Flickable;
        if (viewport)
            viewport.contentY = 0;
    }

    onAboutToShow: {
        started = running;
        waitingForChecks = false;
        checks = [];
        scrollToTop();
    }
    onClosed: {
        if (running)
            tester.cancel();
    }
    onFinishedChanged: {
        if (finished)
            scrollToTop();
    }

    onRunningChanged: completeChecks()
    onReportChanged: completeChecks()

    Connections {
        target: wizard.started ? wizard.diagnostics : null
        function onRecordingChecksChanged() { wizard.completeChecks(); }
    }

    contentItem: ColumnLayout {
        id: body
        spacing: Theme.spacingMedium

        Label {
            objectName: wizard.testMode === "dma-buf" ? "dmaBufWizardTitle" : "guidedWizardTitle"
            Layout.fillWidth: true
            text: wizard.title
            font.pixelSize: Theme.fontSizeLarge
            font.weight: Font.Bold
            color: Theme.textColor
            wrapMode: Text.WordWrap
        }

        ScrollView {
            id: scroll
            objectName: wizard.testMode === "dma-buf" ? "dmaBufWizardScroll" : "guidedWizardScroll"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            implicitHeight: information.implicitHeight
            contentWidth: availableWidth
            contentHeight: information.implicitHeight
            clip: true
            padding: 0
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                id: information
                width: scroll.availableWidth
                spacing: Theme.spacingMedium

                TroubleshooterSteps {
                    objectName: "troubleshooterSteps"
                    Layout.fillWidth: true
                    visible: !wizard.started
                    steps: wizard.steps
                }

                Label {
                    Layout.fillWidth: true
                    visible: !wizard.started && wizard.tester !== null && !wizard.tester.available
                    text: qsTr("Stop recording and Background Clips before starting this test.")
                    wrapMode: Text.WordWrap
                    color: Theme.warningColor
                }

                Label {
                    objectName: "troubleshooterStatus"
                    Layout.fillWidth: true
                    visible: wizard.started
                    text: {
                        if (wizard.finished)
                            return wizard.report.summary || "";
                        if (wizard.running)
                            return wizard.tester.stage;
                        return qsTr("Finishing automatic checks…");
                    }
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    color: wizard.finished ? wizard.statusColor : Theme.textSecondaryColor
                    font.pixelSize: Theme.fontSizeNormal
                    lineHeight: 1.2
                }

                BusyIndicator {
                    Layout.alignment: Qt.AlignHCenter
                    running: wizard.started && !wizard.finished && !wizard.readyForAudio
                    visible: running
                }

                Rectangle {
                    objectName: "troubleshooterResultPanel"
                    visible: wizard.finished
                    Layout.fillWidth: true
                    implicitHeight: results.implicitHeight + Theme.spacingMedium * 2
                    radius: Theme.radiusSmall
                    color: Theme.withOpacity(Theme.textColor, 0.04)
                    border.color: Theme.borderColor

                    ColumnLayout {
                        id: results
                        x: Theme.spacingMedium
                        y: Theme.spacingMedium
                        width: parent.width - Theme.spacingMedium * 2
                        spacing: Theme.spacingSmall

                        Label {
                            objectName: wizard.testMode === "dma-buf" ? "dmaBufTestResults" : "guidedTestResults"
                            Layout.fillWidth: true
                            text: wizard.reportDetails.length > 0
                                ? qsTr("Result: %1\n%2").arg(wizard.statusLabel).arg(wizard.reportDetails)
                                : qsTr("Result: %1").arg(wizard.statusLabel)
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: Theme.textSecondaryColor
                            font.pixelSize: Theme.fontSizeSmall
                            lineHeight: 1.2
                        }

                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: 1
                            visible: wizard.checks.length > 0
                            color: Theme.borderColor
                        }

                        Label {
                            Layout.fillWidth: true
                            visible: wizard.checks.length > 0
                            text: qsTr("Automatic checks")
                            font.pixelSize: Theme.fontSizeSmall
                            font.weight: Font.DemiBold
                            color: Theme.textColor
                        }

                        Repeater {
                            model: wizard.checks
                            delegate: Label {
                                required property var modelData
                                Layout.fillWidth: true
                                text: modelData.statusText
                                    ? qsTr("%1 (%2): %3").arg(modelData.title).arg(modelData.statusText).arg(modelData.detail)
                                    : qsTr("%1: %2").arg(modelData.title).arg(modelData.detail)
                                textFormat: Text.PlainText
                                wrapMode: Text.Wrap
                                color: Theme.textSecondaryColor
                                font.pixelSize: Theme.fontSizeSmall
                                lineHeight: 1.2
                            }
                        }
                    }
                }

                Repeater {
                    model: wizard.notes
                    delegate: Label {
                        required property string modelData
                        Layout.fillWidth: true
                        text: modelData
                        textFormat: Text.PlainText
                        wrapMode: Text.WordWrap
                        color: Theme.textMutedColor
                        font.pixelSize: Theme.fontSizeSmall
                        lineHeight: 1.2
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spacingSmall
            Item { Layout.fillWidth: true }
            TrophyButton {
                text: wizard.running ? qsTr("Cancel") : qsTr("Close")
                onClicked: wizard.close()
            }
            TrophyButton {
                objectName: wizard.testMode === "dma-buf" ? "startDmaBufTest" : "startGuidedTest"
                visible: !wizard.started || wizard.finished || wizard.readyForAudio
                text: wizard.readyForAudio ? qsTr("Check Audio")
                    : wizard.finished ? qsTr("Test Again") : qsTr("Start Test")
                baseColor: Theme.accentColor
                enabled: wizard.readyForAudio || (wizard.tester !== null && wizard.tester.available && !wizard.tester.busy)
                opacity: enabled ? 1 : 0.5
                onClicked: {
                    if (wizard.readyForAudio)
                        wizard.tester.checkAudio();
                    else
                        wizard.begin();
                }
            }
        }
    }
}
