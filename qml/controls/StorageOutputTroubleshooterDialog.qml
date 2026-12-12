/* SPDX-License-Identifier: GPL-3.0-or-later */
pragma ComponentBehavior: Bound
import "../styles"
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

TrophyDialog {
    id: wizard
    objectName: "storageOutputWizard"
    property var troubleshooter: null
    title: qsTr("Storage and Output Tester")
    width: Math.min(700, parent ? parent.width - Theme.spacingLarge * 2 : 700)
    padding: Theme.spacingLarge
    implicitHeight: Math.min(body.implicitHeight + topPadding + bottomPadding,
                             parent ? parent.height - Theme.spacingLarge * 2 : 800)
    closePolicy: Popup.CloseOnEscape

    readonly property bool available: troubleshooter !== null && troubleshooter.available
    readonly property bool busy: troubleshooter !== null && troubleshooter.busy
    property bool started: false
    property bool writeRequested: false
    readonly property bool finished: started && !busy
    readonly property string summaryText: troubleshooter !== null
        ? (troubleshooter.summaryText || "")
        : qsTr("Storage diagnostics are unavailable in this build.")
    readonly property var rows: troubleshooter !== null ? (troubleshooter.rows || []) : []
    readonly property string testNote: qsTr("The write test creates and removes a small non-media file in the recording folder. It checks write, flush, rename and read-back. It does not delete recordings, change settings, or run without enough free space.")

    onAboutToShow: {
        started = busy;
        writeRequested = busy;
    }

    function startChecks(writeTest) {
        started = true;
        writeRequested = writeTest;
        troubleshooter.refresh();
        if (writeTest)
            troubleshooter.runWriteTest();
        list.positionViewAtBeginning();
    }

    contentItem: ColumnLayout {
        id: body
        spacing: Theme.spacingMedium

        Label {
            objectName: "storageOutputTitle"
            text: wizard.title
            font.pixelSize: Theme.fontSizeLarge
            font.weight: Font.Bold
            color: Theme.textColor
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }

        TroubleshooterSteps {
            Layout.fillWidth: true
            visible: !wizard.started
            steps: [
                qsTr("Click Run Write Test to check the current recording folder."),
                qsTr("Trophy checks storage headroom, then writes and reads back a disposable file if there is room."),
                qsTr("Review the folder, space, storage limit, and write results together.")
            ]
        }

        Label {
            Layout.fillWidth: true
            visible: !wizard.started
            text: wizard.available ? wizard.testNote : wizard.summaryText
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: Theme.textMutedColor
            font.pixelSize: Theme.fontSizeSmall
        }

        Label {
            objectName: "storageOutputSummary"
            Layout.fillWidth: true
            visible: wizard.started
            text: wizard.busy ? qsTr("Checking the recording folder…") : wizard.summaryText
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            font.pixelSize: Theme.fontSizeNormal
            font.weight: Font.DemiBold
            color: Theme.textColor
        }

        BusyIndicator {
            objectName: "storageOutputBusy"
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredHeight: running ? implicitHeight : 0
            running: wizard.busy
            visible: running
        }

        Frame {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            implicitHeight: list.contentHeight + topPadding + bottomPadding
            visible: wizard.finished
            padding: Theme.spacingSmall
            background: Rectangle {
                radius: Theme.radiusSmall
                color: Theme.withOpacity(Theme.textColor, 0.04)
                border.color: Theme.borderColor
            }
            contentItem: ListView {
                id: list
                objectName: "storageOutputList"
                clip: true
                spacing: Theme.spacingMedium
                model: wizard.finished ? wizard.rows : []
                ScrollBar.vertical: TrophyScrollBar {}

                // Keep the note in the scroll region so it cannot crowd out the checks.
                footer: Label {
                    objectName: "storageOutputNote"
                    width: list.width
                    topPadding: Theme.spacingMedium
                    text: wizard.testNote
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    color: Theme.textMutedColor
                    font.pixelSize: Theme.fontSizeSmall
                    lineHeight: 1.2
                }

                delegate: ColumnLayout {
                    id: check
                    required property var modelData
                    required property int index
                    width: ListView.view.width
                    spacing: Theme.spacingSmall

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        visible: check.index > 0
                        color: Theme.borderColor
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spacingSmall

                        Label {
                            objectName: "storageOutputCheckTitle"
                            Layout.fillWidth: true
                            text: check.modelData.title || ""
                            textFormat: Text.PlainText
                            color: Theme.textColor
                            font.pixelSize: Theme.fontSizeNormal
                            font.weight: Font.Medium
                            wrapMode: Text.WordWrap
                        }
                        Label {
                            objectName: "storageOutputCheckStatus"
                            text: check.modelData.statusText || ""
                            font.pixelSize: Theme.fontSizeSmall
                            font.weight: Font.DemiBold
                            color: check.modelData.status === "passed"
                                ? Theme.successColor
                                : (check.modelData.status === "failed"
                                    ? Theme.errorColor : Theme.textMutedColor)
                        }
                    }

                    Label {
                        objectName: "storageOutputCheckDetail"
                        Layout.fillWidth: true
                        text: check.modelData.detail || ""
                        textFormat: Text.PlainText
                        wrapMode: Text.WordWrap
                        color: Theme.textSecondaryColor
                        font.pixelSize: Theme.fontSizeSmall
                        lineHeight: 1.2
                    }

                    Repeater {
                        model: check.modelData.fields || []
                        delegate: RowLayout {
                            id: fieldRow
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: Theme.spacingSmall

                            Label {
                                objectName: "storageOutputFieldLabel"
                                Layout.preferredWidth: 132
                                Layout.alignment: Qt.AlignTop
                                text: fieldRow.modelData.label || ""
                                textFormat: Text.PlainText
                                color: Theme.textMutedColor
                                font.pixelSize: Theme.fontSizeSmall
                                wrapMode: Text.WordWrap
                            }
                            Label {
                                objectName: "storageOutputFieldValue"
                                Layout.fillWidth: true
                                text: fieldRow.modelData.value || ""
                                textFormat: Text.PlainText
                                color: Theme.textColor
                                font.pixelSize: Theme.fontSizeSmall
                                wrapMode: Text.WrapAnywhere
                            }
                        }
                    }
                }
            }
        }

        RowLayout {
            objectName: "storageOutputActions"
            Layout.fillWidth: true
            spacing: Theme.spacingSmall
            Item { Layout.fillWidth: true }
            TrophyButton {
                objectName: "refreshStorageOutput"
                visible: !wizard.started
                text: qsTr("Check Only")
                enabled: wizard.available
                onClicked: wizard.startChecks(false)
            }
            TrophyButton {
                objectName: "closeStorageOutput"
                text: qsTr("Close")
                onClicked: wizard.close()
            }
            TrophyButton {
                objectName: "runStorageWriteTest"
                visible: !wizard.busy
                text: wizard.finished && wizard.writeRequested ? qsTr("Test Again") : qsTr("Run Write Test")
                baseColor: Theme.accentColor
                enabled: wizard.available && !wizard.busy
                opacity: enabled ? 1 : 0.5
                onClicked: wizard.startChecks(true)
            }
        }
    }
}
