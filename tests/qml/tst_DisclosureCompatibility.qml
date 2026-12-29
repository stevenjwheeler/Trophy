/*
 * Trophy - Game recording and clipping
 * Copyright (C) 2026
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

import QtQuick
import QtTest

TestCase {
    name: "DisclosureCompatibility"

    function test_load_data() {
        return [
            {
                tag: "settings section",
                path: "../../qml/controls/SettingsSectionCard.qml"
            },
            {
                tag: "share export",
                path: "../../qml/components/ShareExportDialog.qml"
            }
        ];
    }

    function test_load(row) {
        const component = Qt.createComponent(Qt.resolvedUrl(row.path));
        compare(component.status, Component.Ready, component.errorString());
    }
}
