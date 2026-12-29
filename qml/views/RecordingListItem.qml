/*
 * Trophy - Game recording and clipping
 * Copyright (C) 2026
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

pragma ComponentBehavior: Bound
import "../styles"
import QtQuick
import QtQuick.Controls
import QtQuick.Effects
import QtQuick.Layouts

ItemDelegate {
    id: root
    // Explicit dependencies; defaults preserve engine/creation-context hosts.
    property var hostWindow: typeof window !== "undefined" ? window : null // qmllint disable unqualified
    property var library: typeof recordingLibrary !== "undefined" ? recordingLibrary : null // qmllint disable unqualified
    property var recorder: typeof recordingManager !== "undefined" ? recordingManager : null // qmllint disable unqualified

    property var recording: null
    property bool live: false
    property bool keyboardCurrent: false
    property int cardIndex: -1
    property HoverPreview previewController: null
    property HoverPreview requestedController: null
    property bool previewAllowed: true
    readonly property string previewPath: recording ? recording.filePath : ""
    readonly property bool previewEligible: !live && hovered && visible && previewAllowed && !isSelectionModeActive && previewPath.length > 0
    readonly property bool previewArmed: currentPreview !== null
    readonly property bool previewFailed: previewController !== null && previewController.failedTarget === previewSurface
    readonly property HoverPreview currentPreview: previewController !== null && previewController.target === previewSurface ? previewController : null
    readonly property bool previewVisible: currentPreview !== null && currentPreview.frameReady

    function resetPreview() {
        if (requestedController && requestedController !== previewController)
            requestedController.release(previewSurface);
        requestedController = previewController;
        if (!previewController)
            return;
        if (previewEligible)
            previewController.request(previewSurface, root.library.localFileUrl(previewPath));
        else
            previewController.release(previewSurface);
    }
    onPreviewControllerChanged: resetPreview()
    onPreviewEligibleChanged: resetPreview()
    onPreviewPathChanged: resetPreview()
    onRecordingChanged: resetPreview()

    Component.onDestruction: {
        if (requestedController)
            requestedController.release(previewSurface);
    }
    readonly property bool isSelected: !!(root.recording && root.hostWindow && root.hostWindow.selectedRecordings && root.hostWindow.selectedRecordings.indexOf(root.recording.filePath) !== -1)
    readonly property bool isSelectionModeActive: !!(root.hostWindow && root.hostWindow.selectedRecordings && root.hostWindow.selectedRecordings.length > 0)
    readonly property bool showSelection: !root.live && (root.hovered || root.isSelectionModeActive)
    property real selectionReveal: root.showSelection ? 1 : 0
    Behavior on selectionReveal {
        NumberAnimation {
            duration: 160
            easing.type: Easing.OutCubic
        }
    }
    readonly property bool captureProtected: !!root.recording && !!root.recording.protectedFromCleanup
    readonly property bool showProtection: !root.live && !!root.recording && (root.hovered || root.captureProtected)
    property real protectionReveal: root.showProtection ? 1 : 0
    Behavior on protectionReveal {
        NumberAnimation {
            duration: 160
            easing.type: Easing.OutCubic
        }
    }
    // Same identity rule as RecordingCard: the container tag wins and
    // survives renames; the filename suffix covers older files and the
    // first paint before the background probe lands.
    readonly property bool isClip: !!(root.recording && (root.recording.isClip || (root.recording.fileName || "").endsWith("_Replay.mkv")))

    function activate(modifiers) {
        if (!root.recording)
            return;
        if (root.isSelectionModeActive || (modifiers & (Qt.ControlModifier | Qt.ShiftModifier))) {
            if (modifiers & Qt.ShiftModifier)
                root.hostWindow.shiftSelectRange(root.cardIndex);
            else {
                root.hostWindow.toggleSelection(root.recording.filePath);
                root.hostWindow.lastSelectedIndex = root.cardIndex;
            }
        } else {
            root.hostWindow.openPlayer(root.recording.filePath);
        }
    }

    function formatDuration(seconds) {
        if (!seconds || seconds <= 0)
            return "0:00";

        var h = Math.floor(seconds / 3600);
        var m = Math.floor((seconds % 3600) / 60);
        var s = seconds % 60;
        if (h > 0)
            return h + ":" + m.toString().padStart(2, '0') + ":" + s.toString().padStart(2, '0');
        return m + ":" + s.toString().padStart(2, '0');
    }

    function formatSize(bytes) {
        if (!bytes || bytes <= 0)
            return "0 B";
        var kb = 1024;
        var mb = kb * 1024;
        var gb = mb * 1024;
        if (bytes >= gb)
            return (bytes / gb).toFixed(1) + " GB";
        if (bytes >= mb)
            return (bytes / mb).toFixed(1) + " MB";
        if (bytes >= kb)
            return (bytes / kb).toFixed(0) + " KB";
        return bytes + " B";
    }

    width: ListView.view ? ListView.view.width : 0
    height: 92
    padding: 10
    horizontalPadding: 12
    hoverEnabled: !root.live
    focusPolicy: Qt.ClickFocus
    onClicked: root.activate(0)

    MouseArea {
        anchors.fill: parent
        onClicked: mouse => root.activate(mouse.modifiers)
    }

    background: Rectangle {
        color: Theme.cardColor
        radius: Theme.radiusMedium
    }

    Rectangle {
        objectName: "recordingKeyboardOutline"
        anchors.fill: parent
        anchors.margins: 2
        z: 30
        color: "transparent"
        radius: Math.max(0, Theme.radiusMedium - 2)
        border.width: 3
        border.color: Theme.textColor
        visible: root.keyboardCurrent
    }

    contentItem: RowLayout {
        z: 1
        spacing: 0

        // One compact gutter: selection above a circular lock. Either
        // control can remain visible independently when the row is idle.
        Item {
            objectName: "listSelectionSlot"
            Layout.preferredWidth: (18 + Theme.spacingNormal) * Math.max(root.selectionReveal, root.protectionReveal)
            Layout.preferredHeight: 18 * (root.selectionReveal + root.protectionReveal) + Theme.spacingSmall * Math.min(root.selectionReveal, root.protectionReveal)
            Layout.alignment: Qt.AlignVCenter

            Rectangle {
                objectName: "listSelection"
                width: 18
                height: 18
                radius: 5
                color: root.isSelected ? Theme.primaryColor : "transparent"
                border.color: root.isSelected ? Theme.primaryColor : Theme.textSecondaryColor
                border.width: 1.5
                opacity: root.selectionReveal
                visible: root.selectionReveal > 0
                enabled: root.showSelection

                Item {
                    anchors.centerIn: parent
                    width: 7
                    height: 7
                    visible: root.isSelected
                    rotation: 45
                    anchors.verticalCenterOffset: -2
                    anchors.horizontalCenterOffset: -1

                    Rectangle {
                        width: 2
                        height: 7
                        color: "white"
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                    }
                    Rectangle {
                        width: 3
                        height: 2
                        color: "white"
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: mouse => {
                        if (root.recording) {
                            if (mouse.modifiers & Qt.ShiftModifier) {
                                root.hostWindow.shiftSelectRange(root.cardIndex);
                            } else {
                                root.hostWindow.toggleSelection(root.recording.filePath);
                                root.hostWindow.lastSelectedIndex = root.cardIndex;
                            }
                        }
                    }
                    cursorShape: Qt.PointingHandCursor
                }
            }

            ToolButton {
                id: protectionButton
                focusPolicy: Qt.ClickFocus
                objectName: "captureProtectionButton"
                width: 18
                height: 18
                y: (18 + Theme.spacingSmall) * root.selectionReveal
                padding: 0
                horizontalPadding: 0
                visible: root.protectionReveal > 0
                opacity: root.protectionReveal
                enabled: root.showProtection
                icon.source: "qrc:/icons/lock.svg"
                icon.width: 14
                icon.height: 14
                icon.color: root.captureProtected ? "white" : Theme.textSecondaryColor
                Accessible.name: qsTr("Protect from auto-cleanup")
                ToolTip.text: root.captureProtected ? qsTr("Protected from auto-cleanup — click to unprotect") : qsTr("Protect from auto-cleanup (manual deletion still allowed)")
                ToolTip.visible: hovered
                onClicked: {
                    if (root.recording)
                        root.hostWindow.toggleCaptureProtection(root.recording.filePath);
                }
                background: Rectangle {
                    radius: 9
                    color: root.captureProtected ? Theme.primaryColor : "transparent"
                    border.color: root.captureProtected ? Theme.primaryColor : Theme.textSecondaryColor
                    border.width: 1.5
                }
            }
        }

        // Only the small app icon overlays the preview; metadata stays
        // in the details column.
        Rectangle {
            objectName: "listThumbnail"
            Layout.preferredWidth: 128
            Layout.preferredHeight: 72
            Layout.alignment: Qt.AlignVCenter
            Layout.rightMargin: Theme.spacingNormal
            radius: Theme.radiusMedium
            color: root.live ? Theme.surfaceColor : "black"
            clip: true

            // Keep VideoOutput's ancestors visible; mask the live layer,
            // just like grid cards, rather than sampling a hidden subtree.
            Item {
                id: previewSurface
                anchors.fill: parent
                visible: !root.live
                layer.enabled: true
                layer.effect: MultiEffect {
                    maskEnabled: true
                    maskSource: sourceMask
                }
                Image {
                    anchors.fill: parent
                    source: root.recording && root.recording.thumbnailPath ? root.library.localFileUrl(root.recording.thumbnailPath) : "qrc:/icons/video.svg"
                    fillMode: Image.PreserveAspectCrop
                    opacity: root.recording && root.recording.thumbnailPath ? 1.0 : 0.3
                }
            }

            Rectangle {
                id: sourceMask
                anchors.fill: parent
                radius: Theme.radiusMedium
                color: "black"
                visible: false
                layer.enabled: true
            }

            RecordingGameIcon {
                objectName: "listGameIcon"
                gameName: root.live ? root.recorder.currentGameName : (root.recording ? root.recording.gameName : "")
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.margins: 6
                width: 24
                height: width
            }

            Rectangle {
                anchors.centerIn: parent
                width: 20
                height: 20
                radius: 10
                color: Theme.primaryColor
                visible: root.live

                SequentialAnimation on opacity {
                    running: root.live && root.visible
                    loops: Animation.Infinite
                    NumberAnimation {
                        to: 0.3
                        duration: 700
                        easing.type: Easing.InOutSine
                    }
                    NumberAnimation {
                        to: 1
                        duration: 700
                        easing.type: Easing.InOutSine
                    }
                }
            }
        }

        // Stable three-line hierarchy: title, type + duration + size, date.
        ColumnLayout {
            objectName: "listDetails"
            spacing: 4
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignVCenter
            Layout.rightMargin: Theme.spacingNormal

            Label {
                objectName: "listTitle"
                text: root.live ? (root.recorder.currentGameName || qsTr("Recording…")) : (root.recording ? (root.isClip ? qsTr("%1 Clip").arg(root.recording.gameName || qsTr("Unknown Game")) : (root.recording.gameName || qsTr("Unknown Game"))) : "")
                color: Theme.textColor
                font.pixelSize: Theme.fontSizeNormal
                font.weight: Font.Bold
                elide: Text.ElideRight
                Layout.fillWidth: true
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Label {
                    objectName: "listType"
                    text: root.live ? qsTr("● REC") : (root.isClip ? qsTr("Clip") : qsTr("Recording"))
                    color: root.isSelected ? (root.isClip ? Theme.selectedClipTextColor : Theme.selectedRecordingTypeTextColor) : (root.isClip ? Theme.highlightedTextColor : Theme.recordingTypeTextColor)
                    font.pixelSize: Theme.fontSizeTiny
                    font.weight: Font.Medium
                }

                Label {
                    objectName: "listMetadata"
                    text: root.live ? "• " + root.formatDuration(Math.floor(root.recorder.recordingDuration / 1000)) + " • " + root.formatSize(root.recorder.recordingSize) : (root.recording ? "• " + root.formatDuration(root.recording.duration) + " • " + root.formatSize(root.recording.size) : "")
                    color: Theme.textSecondaryColor
                    font.pixelSize: Theme.fontSizeTiny
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }

            Label {
                text: root.live ? qsTr("Recording in progress") : (root.recording ? Qt.formatDateTime(new Date(root.recording.date), "MMM d, yyyy HH:mm") : "")
                color: root.isSelected ? Theme.selectedRecordingDateColor : Theme.recordingDateColor
                font.pixelSize: Theme.fontSizeTiny
                elide: Text.ElideRight
                Layout.fillWidth: true
            }
        }

        Row {
            objectName: "listActions"
            // Opacity, rather than visibility, preserves the action slot
            // so titles and metadata never jump when the pointer enters.
            opacity: !root.live && root.hovered && !root.isSelectionModeActive ? 1 : 0
            enabled: !root.live && root.hovered && !root.isSelectionModeActive
            Behavior on opacity {
                NumberAnimation {
                    duration: Theme.animationFast
                }
            }
            spacing: Theme.spacingSmall
            Layout.alignment: Qt.AlignVCenter
            Layout.rightMargin: Theme.spacingSmall

            RoundButton {
                id: playButton
                focusPolicy: Qt.ClickFocus
                width: 32
                height: 32
                icon.source: "qrc:/icons/play.svg"
                icon.color: "white"
                icon.width: 16
                icon.height: 16
                Accessible.name: qsTr("Play")
                ToolTip.text: qsTr("Play")
                ToolTip.visible: hovered
                ToolTip.delay: 600
                onClicked: {
                    if (root.recording)
                        root.hostWindow.openPlayer(root.recording.filePath);
                }

                background: Rectangle {
                    radius: 16
                    color: playButton.hovered ? Theme.primaryHoverColor : Theme.primaryColor
                    border.color: playButton.hovered ? "#ffffffff" : "#00ffffff"
                    border.width: 1.5
                    scale: playButton.hovered ? 1.08 : 1.0
                    Behavior on scale {
                        NumberAnimation {
                            duration: 150
                            easing.type: Easing.OutCubic
                        }
                    }
                    Behavior on color {
                        ColorAnimation {
                            duration: 150
                        }
                    }
                }
            }

            RoundButton {
                id: shareButton
                focusPolicy: Qt.ClickFocus
                objectName: "listShareExport"
                width: 32
                height: 32
                icon.source: "qrc:/icons/share.svg"
                icon.color: "white"
                icon.width: 16
                icon.height: 16
                Accessible.name: qsTr("Export to share")
                ToolTip.text: qsTr("Export to share")
                ToolTip.visible: hovered
                ToolTip.delay: 600
                onClicked: {
                    if (root.recording)
                        root.hostWindow.openShareExport(root.recording.filePath);
                }
                background: Rectangle {
                    radius: 16
                    color: shareButton.hovered ? "#e6353f5c" : "#b31a2238"
                    border.color: shareButton.hovered ? "#b3ffffff" : "#59ffffff"
                    border.width: 1.5
                    scale: shareButton.hovered ? 1.08 : 1.0
                    Behavior on scale {
                        NumberAnimation {
                            duration: 150
                            easing.type: Easing.OutCubic
                        }
                    }
                    Behavior on color {
                        ColorAnimation {
                            duration: 150
                        }
                    }
                }
            }

            RoundButton {
                id: renameButton
                focusPolicy: Qt.ClickFocus
                width: 32
                height: 32
                icon.source: "qrc:/icons/edit.svg"
                icon.color: "white"
                icon.width: 16
                icon.height: 16
                Accessible.name: qsTr("Rename")
                ToolTip.text: qsTr("Rename")
                ToolTip.visible: hovered
                ToolTip.delay: 600
                onClicked: {
                    if (root.recording)
                        root.hostWindow.requestRename(root.recording.filePath, root.recording.gameName);
                }

                background: Rectangle {
                    radius: 16
                    color: renameButton.hovered ? "#e6353f5c" : "#b31a2238"
                    border.color: renameButton.hovered ? "#b3ffffff" : "#59ffffff"
                    border.width: 1.5
                    scale: renameButton.hovered ? 1.08 : 1.0
                    Behavior on scale {
                        NumberAnimation {
                            duration: 150
                            easing.type: Easing.OutCubic
                        }
                    }
                    Behavior on color {
                        ColorAnimation {
                            duration: 150
                        }
                    }
                }
            }

            RoundButton {
                id: deleteButton
                focusPolicy: Qt.ClickFocus
                width: 32
                height: 32
                icon.source: "qrc:/icons/trash.svg"
                icon.color: "white"
                icon.width: 16
                icon.height: 16
                Accessible.name: qsTr("Delete")
                ToolTip.text: qsTr("Delete")
                ToolTip.visible: hovered
                ToolTip.delay: 600
                onClicked: {
                    if (root.recording)
                        root.hostWindow.confirmDelete(root.recording.filePath, root.recording.fileName);
                }

                background: Rectangle {
                    radius: 16
                    color: deleteButton.hovered ? Theme.errorColor : "#b31a2238"
                    border.color: deleteButton.hovered ? "#ffffffff" : "#59ffffff"
                    border.width: 1.5
                    scale: deleteButton.hovered ? 1.08 : 1.0
                    Behavior on scale {
                        NumberAnimation {
                            duration: 150
                            easing.type: Easing.OutCubic
                        }
                    }
                    Behavior on color {
                        ColorAnimation {
                            duration: 150
                        }
                    }
                }
            }
        }
    }

    // Same border overlay + selected tint + scale as the grid card.
    Rectangle {
        anchors.fill: parent
        radius: Theme.radiusMedium
        color: root.isSelected ? Theme.recordingSelectionTint : "transparent"
        border.color: root.isSelected ? Theme.primaryColor : (root.hovered ? Theme.primaryColor : Theme.borderColor)
        border.width: root.isSelected ? 2 : (root.hovered ? 2 : 1)
        z: 10
    }
}
