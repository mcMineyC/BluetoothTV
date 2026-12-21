// Renders the BluetoothTV main-menu icon:  swift make-icon.swift Resources
// Black and white like the stock Settings icons: a white Bluetooth rune on a dark grey gradient.
import AppKit

func render(_ w: Int, _ h: Int, _ path: String, _ draw: (CGContext, CGFloat, CGFloat) -> Void) {
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: w, pixelsHigh: h, bitsPerSample: 8,
        samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    let g = NSGraphicsContext(bitmapImageRep: rep)!
    NSGraphicsContext.current = g
    draw(g.cgContext, CGFloat(w), CGFloat(h))
    g.flushGraphics()
    try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: path))
}

// The rune in a 100 x 100 box (y up), same path as BTVRuneLayer.
func rune(_ c: CGContext, _ cx: CGFloat, _ cy: CGFloat, _ size: CGFloat, _ width: CGFloat) {
    let s = size / 100
    let pts: [(CGFloat, CGFloat)] = [(26, 30), (72, 70), (50, 90), (50, 10), (72, 30), (26, 70)]
    c.setStrokeColor(.white); c.setLineWidth(width); c.setLineJoin(.round); c.setLineCap(.round)
    c.beginPath()
    for (i, p) in pts.enumerated() {
        let pt = CGPoint(x: cx + (p.0 - 50) * s, y: cy - (p.1 - 50) * s)
        if i == 0 { c.move(to: pt) } else { c.addLine(to: pt) }
    }
    c.strokePath()
}

func text(_ s: String, _ size: CGFloat, centeredIn w: CGFloat, y: CGFloat) {
    let attrs: [NSAttributedString.Key: Any] = [.font: NSFont.systemFont(ofSize: size, weight: .light), .foregroundColor: NSColor.white]
    let str = NSAttributedString(string: s, attributes: attrs)
    str.draw(at: CGPoint(x: (w - str.size().width) / 2, y: y))
}

let out = CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : "Resources"
let top = CGColor(red: 0.24, green: 0.24, blue: 0.26, alpha: 1)
let bottom = CGColor(red: 0.07, green: 0.07, blue: 0.08, alpha: 1)

render(640, 360, out + "/AppIcon.png") { c, w, h in
    let grad = CGGradient(colorsSpace: CGColorSpaceCreateDeviceRGB(), colors: [top, bottom] as CFArray, locations: [0, 1])!
    c.drawLinearGradient(grad, start: CGPoint(x: 0, y: h), end: CGPoint(x: 0, y: 0), options: [])
    // no text: the main menu crops the tile to its middle and prints the name (English.lproj) under it
    rune(c, w / 2, h / 2, 170, 14)
}
