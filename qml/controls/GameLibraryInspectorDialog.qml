/* SPDX-License-Identifier: GPL-3.0-or-later */
pragma ComponentBehavior: Bound
import "../styles"
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Read-only dump of the internal launcher catalogue Trophy builds from local
// metadata. One flat block per merged catalogue entry shows every field the
// library reader recorded (sources, Steam/product ids, installation identity,
// executable, directory, Wine prefix, flags), without launcher grouping.
// It never rescans, launches, edits or authorizes anything;
// values update live from the detection service through the
// GameLibraryInspector backend, which owns the merge and row rules.
TrophyDialog {
    id: wizard
    objectName: "gameLibraryInspectorWizard"
    property var inspector: null
    title: qsTr("Game Library Inspector")
    width: Math.min(760, parent ? parent.width - Theme.spacingLarge * 2 : 760)
    padding: Theme.spacingLarge
    implicitHeight: Math.min(body.implicitHeight + topPadding + bottomPadding,
                             parent ? parent.height - Theme.spacingLarge * 2 : 800)
    closePolicy: Popup.CloseOnEscape

    property bool started: false
    readonly property bool scanning: inspector ? inspector.scanning : false
    readonly property bool ready: inspector ? inspector.ready : false
    readonly property bool finished: started && ready && !scanning
    readonly property string summaryText: inspector
        ? (inspector.summaryText || "")
        : qsTr("Library data is unavailable in this build.")
    // One flat, virtualized list so a large Steam library stays responsive.
    readonly property var rows: inspector ? (inspector.rows || []) : []

    onAboutToShow: started = false

    contentItem: ColumnLayout {
        id: body
        spacing: Theme.spacingMedium

        Label {
            objectName: "gameLibraryInspectorTitle"
            text: wizard.title
            font.pixelSize: Theme.fontSizeLarge
            font.weight: Font.Bold
            color: Theme.textColor
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }

        TroubleshooterSteps {
            Layout.fillWidth: true
            visible: !wizard.started && wizard.inspector !== null
            steps: [
                qsTr("Click Inspect Library to read Trophy’s current launcher catalogue."),
                qsTr("If a scan is already running, wait for it to finish."),
                qsTr("Review the game count, merged entries, and recorded metadata together.")
            ]
        }

        Label {
            objectName: "gameLibraryInspectorSummary"
            Layout.fillWidth: true
            visible: wizard.started || wizard.inspector === null
            text: wizard.summaryText
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            font.pixelSize: Theme.fontSizeNormal
            font.weight: Font.DemiBold
            color: wizard.ready ? Theme.textColor : Theme.textSecondaryColor
        }

        BusyIndicator {
            objectName: "gameLibraryInspectorBusy"
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredHeight: running ? implicitHeight : 0
            running: wizard.started && wizard.scanning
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
                objectName: "gameLibraryInspectorList"
                clip: true
                spacing: Theme.spacingMedium
                model: wizard.finished ? wizard.rows : []
                ScrollBar.vertical: TrophyScrollBar {}

                // Keep the note in the scroll region so it cannot crowd out the catalogue.
                footer: Label {
                    width: list.width
                    topPadding: Theme.spacingMedium
                    text: qsTr("Read-only dump of the merged internal catalogue. Entries with the same installation identity are merged into one game; every field Trophy recorded for it is shown. This data only describes discovery: it never authorizes recording, and Trophy never launches or modifies these entries.")
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    color: Theme.textMutedColor
                    font.pixelSize: Theme.fontSizeSmall
                    lineHeight: 1.2
                }

                delegate: ColumnLayout {
                    id: entry
                    required property var modelData
                    required property int index
                    width: ListView.view.width
                    spacing: Theme.spacingSmall

                    Label {
                        objectName: "gameLibraryInspectorEmpty"
                        Layout.fillWidth: true
                        visible: entry.modelData.kind === "empty"
                        text: entry.modelData.kind === "empty"
                            ? (entry.modelData.text || "") : ""
                        textFormat: Text.PlainText
                        wrapMode: Text.WordWrap
                        color: Theme.textMutedColor
                        font.pixelSize: Theme.fontSizeSmall
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: entry.modelData.kind === "entry"
                        spacing: Theme.spacingSmall / 2

                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 1
                            Layout.bottomMargin: Theme.spacingSmall
                            visible: entry.index > 0
                            color: Theme.borderColor
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.spacingSmall

                            Label {
                                objectName: "gameLibraryInspectorEntryName"
                                Layout.fillWidth: true
                                text: entry.modelData.kind === "entry"
                                    ? (entry.modelData.title || "") : ""
                                color: Theme.textColor
                                font.pixelSize: Theme.fontSizeNormal
                                font.weight: Font.Medium
                                wrapMode: Text.WordWrap
                            }
                            Label {
                                objectName: "gameLibraryInspectorEntrySource"
                                text: entry.modelData.kind === "entry"
                                    ? (entry.modelData.source || "") : ""
                                color: Theme.textMutedColor
                                font.pixelSize: Theme.fontSizeSmall
                                elide: Text.ElideRight
                            }
                        }

                        Repeater {
                            model: entry.modelData.kind === "entry"
                                ? entry.modelData.fields : []
                            delegate: RowLayout {
                                id: fieldRow
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: Theme.spacingSmall

                                Label {
                                    objectName: "gameLibraryInspectorFieldLabel"
                                    Layout.preferredWidth: 132
                                    Layout.alignment: Qt.AlignTop
                                    text: fieldRow.modelData.label || ""
                                    textFormat: Text.PlainText
                                    color: Theme.textMutedColor
                                    font.pixelSize: Theme.fontSizeSmall
                                    wrapMode: Text.WordWrap
                                }
                                Label {
                                    objectName: "gameLibraryInspectorFieldValue"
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
        }

        RowLayout {
            objectName: "gameLibraryInspectorActions"
            Layout.fillWidth: true
            spacing: Theme.spacingSmall
            Item { Layout.fillWidth: true }
            TrophyButton {
                objectName: "closeGameLibraryInspector"
                text: qsTr("Close")
                onClicked: wizard.close()
            }
            TrophyButton {
                objectName: "inspectGameLibrary"
                visible: !wizard.started && wizard.inspector !== null
                text: qsTr("Inspect Library")
                baseColor: Theme.accentColor
                onClicked: {
                    wizard.started = true;
                    list.positionViewAtBeginning();
                }
            }
        }
    }
}
