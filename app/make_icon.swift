// Draws the app icon (a chip with "MIPS" on it) into an .iconset folder.
// Usage: swift app/make_icon.swift <out.iconset>
import AppKit

let out = CommandLine.arguments[1]
try? FileManager.default.createDirectory(atPath: out, withIntermediateDirectories: true)

func draw(_ px: Int) -> Data {
  let s = CGFloat(px)
  let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: px, pixelsHigh: px, bitsPerSample: 8,
                             samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                             colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
  NSGraphicsContext.saveGraphicsState()
  NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)

  // background tile
  let tile = NSRect(x: s * 0.1, y: s * 0.1, width: s * 0.8, height: s * 0.8)
  let bg = NSBezierPath(roundedRect: tile, xRadius: s * 0.18, yRadius: s * 0.18)
  NSGradient(starting: NSColor(calibratedRed: 0.13, green: 0.36, blue: 0.80, alpha: 1),
             ending: NSColor(calibratedRed: 0.06, green: 0.16, blue: 0.42, alpha: 1))!.draw(in: bg, angle: -90)

  // chip pins
  NSColor(white: 1, alpha: 0.75).setFill()
  let chip = NSRect(x: s * 0.28, y: s * 0.28, width: s * 0.44, height: s * 0.44)
  for i in 0..<4 {
    let t = chip.minX + chip.width * (CGFloat(i) + 0.5) / 4 - s * 0.02
    for r in [NSRect(x: t, y: chip.maxY, width: s * 0.04, height: s * 0.07),
              NSRect(x: t, y: chip.minY - s * 0.07, width: s * 0.04, height: s * 0.07),
              NSRect(x: chip.minX - s * 0.07, y: t, width: s * 0.07, height: s * 0.04),
              NSRect(x: chip.maxX, y: t, width: s * 0.07, height: s * 0.04)] {
      NSBezierPath(rect: r).fill()
    }
  }
  // chip body
  NSColor(white: 0.08, alpha: 1).setFill()
  NSBezierPath(roundedRect: chip, xRadius: s * 0.04, yRadius: s * 0.04).fill()

  // label
  let font = NSFont.monospacedSystemFont(ofSize: s * 0.11, weight: .bold)
  let attrs: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: NSColor.white]
  let text = NSAttributedString(string: "MIPS", attributes: attrs)
  let size = text.size()
  text.draw(at: NSPoint(x: chip.midX - size.width / 2, y: chip.midY - size.height / 2))

  NSGraphicsContext.restoreGraphicsState()
  return rep.representation(using: .png, properties: [:])!
}

for base in [16, 32, 128, 256, 512] {
  try! draw(base).write(to: URL(fileURLWithPath: "\(out)/icon_\(base)x\(base).png"))
  try! draw(base * 2).write(to: URL(fileURLWithPath: "\(out)/icon_\(base)x\(base)@2x.png"))
}
