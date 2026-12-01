/* SPDX-License-Identifier: GPL-3.0-or-later */
pragma ComponentBehavior: Bound
import "../styles"
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Read-only storage/output diagnostics with one explicit, disposable write test.
// The backend owns every rule (folder/permissions, free space, configured limit,
// the probe with its headroom gate); this file only presents the check rows and
// forwards the buttons. Nothing here changes settings, deletes recordings or
// uploads anything.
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
    readonly property string summaryText: troubleshooter !== null
        ? (troubleshooter.summaryText || "")
        : qsTr("Storage diagnostics are unavailable in this build.")
    readonly property var rows: troubleshooter !== null ? (troubleshooter.rows || []) : []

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

        Label {
            objectName: "storageOutputSummary"
            Layout.fillWidth: true
            text: wizard.summaryText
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

        ListView {
            id: list
            objectName: "storageOutputList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            implicitHeight: contentHeight
            clip: true
            spacing: Theme.spacingMedium
            model: wizard.rows
            ScrollBar.vertical: TrophyScrollBar {}

            // Kept inside the scroll region so a short window keeps the checks
            // visible instead of the note crowding them out.
            footer: Label {
                objectName: "storageOutputNote"
                width: list.width
                topPadding: Theme.spacingMedium
                text: qsTr("The write test creates one uniquely named hidden folder in the recording directory, writes a small file, flushes it to disk, renames it into place, reads it back and removes it. Probe files never use a media extension, so they are never counted as recordings or cleaned up, and the test is refused while the library is over its limit. Nothing is uploaded and no settings are changed.")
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

        RowLayout {
            objectName: "storageOutputActions"
            Layout.fillWidth: true
            spacing: Theme.spacingSmall
            TrophyButton {
                objectName: "refreshStorageOutput"
                text: qsTr("Refresh")
                enabled: wizard.troubleshooter !== null
                onClicked: {
                    if (wizard.troubleshooter)
                        wizard.troubleshooter.refresh()
                }
            }
            Item { Layout.fillWidth: true }
            TrophyButton {
                objectName: "runStorageWriteTest"
                text: qsTr("Run Write Test")
                baseColor: Theme.accentColor
                enabled: wizard.available && !wizard.busy
                opacity: enabled ? 1 : 0.5
                onClicked: {
                    if (wizard.troubleshooter)
                        wizard.troubleshooter.runWriteTest()
                }
            }
            TrophyButton {
                objectName: "closeStorageOutput"
                text: qsTr("Close")
                onClicked: wizard.close()
            }
        }
    }
}
