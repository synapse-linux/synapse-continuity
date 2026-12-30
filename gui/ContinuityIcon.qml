// SPDX-License-Identifier: MIT
pragma ComponentBehavior: Bound
// Deterministic 2D vector icon component for Synapse Continuity (PC types, file types,
// security badges, and navigation sections). Uses Canvas so icons match live Synapse
// theme colors everywhere (Wayland, offscreen CI, and Quickshell plugin hosts).
import QtQuick

Canvas {
    id: iconCanvas

    property string iconName: "file-generic"
    property color strokeColor: "#7aa2f7"
    property int iconSize: 20

    width: iconCanvas.iconSize
    height: iconCanvas.iconSize
    implicitWidth: iconCanvas.iconSize
    implicitHeight: iconCanvas.iconSize
    antialiasing: true

    onIconNameChanged: requestPaint()
    onStrokeColorChanged: requestPaint()
    onWidthChanged: requestPaint()
    onHeightChanged: requestPaint()

    onPaint: {
        const ctx = getContext("2d");
        ctx.reset();
        const w = width;
        const h = height;
        if (w <= 0 || h <= 0) return;

        const scale = Math.min(w, h) / 24.0;
        ctx.save();
        ctx.scale(scale, scale);
        ctx.strokeStyle = iconCanvas.strokeColor;
        ctx.fillStyle = iconCanvas.strokeColor;
        ctx.lineWidth = 1.9;
        ctx.lineCap = "round";
        ctx.lineJoin = "round";

        const kind = iconCanvas.iconName;

        if (kind === "device-laptop") {
            ctx.strokeRect(4, 5, 16, 11);
            ctx.beginPath();
            ctx.moveTo(2, 18.5);
            ctx.lineTo(22, 18.5);
            ctx.stroke();
        } else if (kind === "device-desktop") {
            ctx.strokeRect(3, 4, 18, 12);
            ctx.beginPath();
            ctx.moveTo(12, 16);
            ctx.lineTo(12, 20);
            ctx.moveTo(8, 20);
            ctx.lineTo(16, 20);
            ctx.stroke();
        } else if (kind === "shield-verified") {
            ctx.beginPath();
            ctx.moveTo(12, 3);
            ctx.lineTo(19, 6);
            ctx.lineTo(19, 12);
            ctx.quadraticCurveTo(19, 18, 12, 21);
            ctx.quadraticCurveTo(5, 18, 5, 12);
            ctx.lineTo(5, 6);
            ctx.closePath();
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(8.8, 12.2);
            ctx.lineTo(11.1, 14.5);
            ctx.lineTo(15.4, 9.8);
            ctx.stroke();
        } else if (kind === "folder") {
            ctx.beginPath();
            ctx.moveTo(3, 7);
            ctx.lineTo(9.5, 7);
            ctx.lineTo(11.5, 9);
            ctx.lineTo(21, 9);
            ctx.lineTo(21, 19);
            ctx.lineTo(3, 19);
            ctx.closePath();
            ctx.stroke();
        } else if (kind === "clipboard" || kind === "nav-share") {
            ctx.strokeRect(5, 5, 14, 16);
            ctx.strokeRect(9, 3, 6, 3.5);
            ctx.beginPath();
            ctx.moveTo(8.5, 11);
            ctx.lineTo(15.5, 11);
            ctx.moveTo(8.5, 15);
            ctx.lineTo(13.5, 15);
            ctx.stroke();
        } else if (kind === "file-code") {
            ctx.strokeRect(5, 3.5, 14, 17);
            ctx.beginPath();
            ctx.moveTo(10, 10);
            ctx.lineTo(8, 12);
            ctx.lineTo(10, 14);
            ctx.moveTo(14, 10);
            ctx.lineTo(16, 12);
            ctx.lineTo(14, 14);
            ctx.stroke();
        } else if (kind === "file-image") {
            ctx.strokeRect(4, 4.5, 16, 15);
            ctx.beginPath();
            ctx.arc(9, 9.2, 1.6, 0, Math.PI * 2);
            ctx.fill();
            ctx.beginPath();
            ctx.moveTo(5, 17.5);
            ctx.lineTo(10, 12.5);
            ctx.lineTo(13.5, 15.5);
            ctx.lineTo(16.5, 13);
            ctx.lineTo(19, 17.5);
            ctx.stroke();
        } else if (kind === "file-archive") {
            ctx.strokeRect(4.5, 5, 15, 15);
            ctx.beginPath();
            ctx.moveTo(4.5, 9);
            ctx.lineTo(19.5, 9);
            ctx.moveTo(12, 5);
            ctx.lineTo(12, 16);
            ctx.moveTo(10.5, 12);
            ctx.lineTo(13.5, 12);
            ctx.moveTo(10.5, 15);
            ctx.lineTo(13.5, 15);
            ctx.stroke();
        } else if (kind === "file-media" || kind === "nav-media") {
            ctx.beginPath();
            ctx.arc(12, 12, 8.5, 0, Math.PI * 2);
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(10, 8.5);
            ctx.lineTo(16, 12);
            ctx.lineTo(10, 15.5);
            ctx.closePath();
            ctx.fill();
        } else if (kind === "file-pdf") {
            ctx.strokeRect(5, 3.5, 14, 17);
            ctx.fillRect(5, 7, 14, 3.5);
            ctx.beginPath();
            ctx.moveTo(8.5, 14.5);
            ctx.lineTo(15.5, 14.5);
            ctx.moveTo(8.5, 17.5);
            ctx.lineTo(13, 17.5);
            ctx.stroke();
        } else if (kind === "file-doc") {
            ctx.beginPath();
            ctx.moveTo(5, 3.5);
            ctx.lineTo(14.5, 3.5);
            ctx.lineTo(19, 8);
            ctx.lineTo(19, 20.5);
            ctx.lineTo(5, 20.5);
            ctx.closePath();
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(8.5, 11.5);
            ctx.lineTo(15.5, 11.5);
            ctx.moveTo(8.5, 14.5);
            ctx.lineTo(15.5, 14.5);
            ctx.moveTo(8.5, 17.5);
            ctx.lineTo(12.5, 17.5);
            ctx.stroke();
        } else if (kind === "nav-input") {
            // Keyboard + pointer cursor
            ctx.strokeRect(3, 11, 13, 8);
            ctx.beginPath();
            ctx.moveTo(6, 14);
            ctx.lineTo(7, 14);
            ctx.moveTo(9, 14);
            ctx.lineTo(10, 14);
            ctx.moveTo(12, 14);
            ctx.lineTo(13, 14);
            ctx.moveTo(6.5, 16.8);
            ctx.lineTo(12.5, 16.8);
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(15, 3.5);
            ctx.lineTo(15, 11);
            ctx.lineTo(17.5, 9);
            ctx.lineTo(20.5, 10.5);
            ctx.closePath();
            ctx.fill();
        } else if (kind === "nav-handoff") {
            ctx.beginPath();
            ctx.moveTo(14, 5);
            ctx.lineTo(19, 5);
            ctx.lineTo(19, 10);
            ctx.moveTo(19, 5);
            ctx.lineTo(10, 14);
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(19, 13.5);
            ctx.lineTo(19, 19);
            ctx.lineTo(5, 19);
            ctx.lineTo(5, 5);
            ctx.lineTo(10.5, 5);
            ctx.stroke();
        } else if (kind === "nav-ring") {
            ctx.beginPath();
            ctx.moveTo(12, 4);
            ctx.quadraticCurveTo(17, 4, 17, 10);
            ctx.lineTo(18.5, 16);
            ctx.lineTo(5.5, 16);
            ctx.lineTo(7, 10);
            ctx.quadraticCurveTo(7, 4, 12, 4);
            ctx.closePath();
            ctx.stroke();
            ctx.beginPath();
            ctx.arc(12, 18.5, 1.8, 0, Math.PI);
            ctx.stroke();
        } else if (kind === "nav-devices") {
            ctx.strokeRect(3, 5, 12, 9);
            ctx.beginPath();
            ctx.moveTo(2, 16.5);
            ctx.lineTo(16, 16.5);
            ctx.stroke();
            ctx.strokeRect(15, 9, 6, 10);
        } else if (kind === "os-windows") {
            ctx.strokeRect(4, 4, 7, 7);
            ctx.strokeRect(13, 4, 7, 7);
            ctx.strokeRect(4, 13, 7, 7);
            ctx.strokeRect(13, 13, 7, 7);
        } else if (kind === "os-macos") {
            ctx.strokeRect(9, 9, 6, 6);
            ctx.beginPath();
            ctx.arc(7, 7, 2.5, 0, Math.PI * 2);
            ctx.stroke();
            ctx.beginPath();
            ctx.arc(17, 7, 2.5, 0, Math.PI * 2);
            ctx.stroke();
            ctx.beginPath();
            ctx.arc(7, 17, 2.5, 0, Math.PI * 2);
            ctx.stroke();
            ctx.beginPath();
            ctx.arc(17, 17, 2.5, 0, Math.PI * 2);
            ctx.stroke();
        } else if (kind === "os-linux") {
            ctx.strokeRect(3, 4.5, 18, 15);
            ctx.beginPath();
            ctx.moveTo(7, 9.5);
            ctx.lineTo(10.5, 12);
            ctx.lineTo(7, 14.5);
            ctx.moveTo(12.5, 14.5);
            ctx.lineTo(17, 14.5);
            ctx.stroke();
        } else {
            // file-generic
            ctx.beginPath();
            ctx.moveTo(6, 3.5);
            ctx.lineTo(14.5, 3.5);
            ctx.lineTo(18.5, 7.5);
            ctx.lineTo(18.5, 20.5);
            ctx.lineTo(6, 20.5);
            ctx.closePath();
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(14, 3.5);
            ctx.lineTo(14, 8);
            ctx.lineTo(18.5, 8);
            ctx.stroke();
        }

        ctx.restore();
    }
}
