/* SPDX-License-Identifier: GPL-3.0-or-later */
import "../styles"
import QtMultimedia
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Window

TrophyDialog {
    id: wizard
    required property var tester
    property bool showResult: false
    readonly property var report: showResult && tester !== null ? tester.result : ({})
    title: qsTr("Dropped Frames and A/V Sync")
    width: Math.min(600, parent ? parent.width - Theme.spacingLarge * 2 : 600)
    padding: Theme.spacingLarge
    implicitHeight: Math.min(body.implicitHeight + topPadding + bottomPadding,
                             parent ? parent.height - Theme.spacingLarge * 2 : 800)
    closePolicy: Popup.CloseOnEscape
    onAboutToShow: showResult = false
    onClosed: {
        if (tester !== null && tester.busy)
            tester.cancel();
    }

    Window {
        id: reference
        objectName: "captureTimingReference"
        title: qsTr("Trophy Timing Reference")
        transientParent: null
        width: 640
        height: 360
        minimumWidth: 480
        minimumHeight: 270
        color: "#181818"
        onVisibleChanged: {
            if (!visible)
                player.stop();
        }

        VideoOutput {
            id: video
            anchors.fill: parent
        }
        MediaPlayer {
            id: player
            source: reference.visible ? "qrc:/diagnostics/capture-timing.mp4" : ""
            audioOutput: AudioOutput { volume: 0.5 }
            videoOutput: video
        }
        Label {
            anchors.centerIn: parent
            visible: player.error !== MediaPlayer.NoError
            text: qsTr("Could not play the reference video.")
            color: "white"
        }
        TrophyButton {
            anchors.centerIn: parent
            visible: player.playbackState === MediaPlayer.StoppedState
                     && player.error === MediaPlayer.NoError
            text: qsTr("Play 12-second test")
            onClicked: {
                player.position = 0;
                player.play();
            }
        }
        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: Theme.spacingLarge
            visible: player.playbackState === MediaPlayer.StoppedState
                     && player.error === MediaPlayer.NoError
            text: qsTr("Start recording this window before playing the test.")
            color: "white"
        }
    }

    FileDialog {
        id: recordingPicker
        title: qsTr("Choose your timing test recording")
        nameFilters: [qsTr("Recordings (*.mkv *.mp4)")]
        onAccepted: {
            if (wizard.tester !== null) {
                wizard.showResult = true;
                wizard.tester.analyze(selectedFile);
            }
        }
    }

    contentItem: ColumnLayout {
        id: body
        spacing: Theme.spacingMedium

        Label {
            Layout.fillWidth: true
            text: wizard.title
            font.pixelSize: Theme.fontSizeLarge
            font.bold: true
            color: Theme.textColor
            wrapMode: Text.WordWrap
        }

        ScrollView {
            id: scroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            implicitHeight: information.implicitHeight
            contentWidth: availableWidth
            contentHeight: information.implicitHeight
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                id: information
                width: scroll.availableWidth
                spacing: Theme.spacingMedium

                TroubleshooterSteps {
                    Layout.fillWidth: true
                    steps: [
                        qsTr("Open the reference window. With no game active, start a normal Trophy recording and select Trophy Timing Reference in the sharing picker."),
                        qsTr("Use Desktop audio so the beeps reach the first audio track. Start playback after recording begins, then stop recording after the 12-second test ends."),
                        qsTr("Close the reference window, reopen this wizard, and choose the saved recording. Trophy reads its first 30 seconds without changing the file.")
                    ]
                }
                Label {
                    Layout.fillWidth: true
                    text: wizard.tester !== null && wizard.tester.busy ? qsTr("Analyzing the recording…") : ""
                    visible: text.length > 0
                    color: Theme.textSecondaryColor
                }
                Label {
                    Layout.fillWidth: true
                    text: {
                        switch (wizard.report.status) {
                        case "passed": return qsTr("Passed");
                        case "warning": return qsTr("Check");
                        case "failed": return qsTr("Failed");
                        case "unverified": return qsTr("Not verified");
                        default: return "";
                        }
                    }
                    visible: text.length > 0
                    color: wizard.report.status === "passed" ? Theme.successColor : Theme.warningColor
                    font.bold: true
                }
                Label {
                    Layout.fillWidth: true
                    text: wizard.report.detail || ""
                    visible: text.length > 0
                    wrapMode: Text.WordWrap
                    textFormat: Text.PlainText
                    color: Theme.textSecondaryColor
                }
                Label {
                    Layout.fillWidth: true
                    text: qsTr("This short test includes playback, desktop capture, and encoding. It cannot verify long-session drift or attribute a stall to one component.")
                    wrapMode: Text.WordWrap
                    color: Theme.textMutedColor
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            TrophyButton {
                text: qsTr("Open Reference")
                enabled: wizard.tester !== null && !wizard.tester.busy
                onClicked: {
                    wizard.close();
                    reference.show();
                    reference.raise();
                }
            }
            Item { Layout.fillWidth: true }
            TrophyButton {
                text: qsTr("Analyze Recording")
                enabled: wizard.tester !== null && !wizard.tester.busy
                baseColor: Theme.accentColor
                onClicked: recordingPicker.open()
            }
            TrophyButton {
                text: qsTr("Close")
                onClicked: wizard.close()
            }
        }
    }
}
