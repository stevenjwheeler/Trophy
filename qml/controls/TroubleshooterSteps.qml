/* SPDX-License-Identifier: GPL-3.0-or-later */
pragma ComponentBehavior: Bound
import "../styles"
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: instructions
    required property var steps
    spacing: Theme.spacingMedium

    Repeater {
        model: instructions.steps

        delegate: RowLayout {
            id: step
            required property int index
            required property string modelData
            Layout.fillWidth: true
            spacing: Theme.spacingSmall

            Label {
                Layout.preferredWidth: 20
                Layout.alignment: Qt.AlignTop
                text: String(step.index + 1) + "."
                font.pixelSize: Theme.fontSizeNormal
                font.weight: Font.DemiBold
                color: Theme.accentColor
            }
            Label {
                Layout.fillWidth: true
                text: step.modelData
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeNormal
                color: Theme.textSecondaryColor
                lineHeight: 1.2
            }
        }
    }
}
