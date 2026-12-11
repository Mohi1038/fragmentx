// Regenerate fragmentx-workflow.gif on macOS:
//   swift docs/assets/render-workflow-gif.swift /tmp/fragmentx-frames
//   ffmpeg -framerate 8 -i /tmp/fragmentx-frames/frame-%03d.png \
//     -filter_complex "[0:v]split[a][b];[a]palettegen=stats_mode=diff[p];[b][p]paletteuse=dither=bayer" \
//     -loop 0 docs/assets/fragmentx-workflow.gif

import AppKit
import CoreGraphics
import CoreText
import Foundation

let width = 1440
let height = 420
let frameCount = 32
let output = CommandLine.arguments.count > 1
  ? URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
  : URL(fileURLWithPath: "/tmp/fragmentx-frames", isDirectory: true)

try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)

func color(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat, _ a: CGFloat = 1) -> CGColor {
  CGColor(red: r, green: g, blue: b, alpha: a)
}

func point(_ x: CGFloat, _ topY: CGFloat) -> CGPoint {
  CGPoint(x: x, y: CGFloat(height) - topY)
}

func polygon(_ context: CGContext, _ points: [(CGFloat, CGFloat)], _ fill: CGColor,
             stroke: CGColor? = nil, lineWidth: CGFloat = 1) {
  guard let first = points.first else { return }
  context.beginPath()
  context.move(to: point(first.0, first.1))
  for item in points.dropFirst() { context.addLine(to: point(item.0, item.1)) }
  context.closePath()
  context.setFillColor(fill)
  context.fillPath()
  if let stroke {
    context.beginPath()
    context.move(to: point(first.0, first.1))
    for item in points.dropFirst() { context.addLine(to: point(item.0, item.1)) }
    context.closePath()
    context.setStrokeColor(stroke)
    context.setLineWidth(lineWidth)
    context.strokePath()
  }
}

func text(_ context: CGContext, _ value: String, x: CGFloat, y: CGFloat,
          size: CGFloat, foreground: CGColor, weight: String = "AvenirNext-Medium") {
  let font = CTFontCreateWithName(weight as CFString, size, nil)
  let attributes = [kCTFontAttributeName: font, kCTForegroundColorAttributeName: foreground] as CFDictionary
  let attributed = CFAttributedStringCreate(nil, value as CFString, attributes)!
  let line = CTLineCreateWithAttributedString(attributed)
  context.textMatrix = .identity
  context.textPosition = CGPoint(x: x, y: CGFloat(height) - y - size)
  CTLineDraw(line, context)
}

func rounded(_ context: CGContext, x: CGFloat, y: CGFloat, w: CGFloat, h: CGFloat,
             radius: CGFloat, fill: CGColor, stroke: CGColor? = nil, lineWidth: CGFloat = 1) {
  let rect = CGRect(x: x, y: CGFloat(height) - y - h, width: w, height: h)
  let path = CGPath(roundedRect: rect, cornerWidth: radius, cornerHeight: radius, transform: nil)
  context.addPath(path)
  context.setFillColor(fill)
  context.fillPath()
  if let stroke {
    context.addPath(path)
    context.setStrokeColor(stroke)
    context.setLineWidth(lineWidth)
    context.strokePath()
  }
}

func drawBlock(_ context: CGContext, x: CGFloat, title: String, detail: String,
               palette: (CGColor, CGColor, CGColor), active: Bool) {
  let y: CGFloat = 188
  let w: CGFloat = 190
  let h: CGFloat = 126
  let d: CGFloat = 22
  let lift: CGFloat = 16
  let edge = active ? color(0.39, 0.94, 0.88, 0.95) : color(0.42, 0.55, 0.74, 0.42)
  polygon(context, [(x,y),(x+d,y-lift),(x+w+d,y-lift),(x+w,y)], palette.0, stroke: edge, lineWidth: active ? 2 : 1)
  polygon(context, [(x+w,y),(x+w+d,y-lift),(x+w+d,y+h-lift),(x+w,y+h)], palette.2, stroke: edge, lineWidth: 1)
  polygon(context, [(x,y),(x+w,y),(x+w,y+h),(x,y+h)], palette.1, stroke: edge, lineWidth: active ? 2 : 1)
  rounded(context, x: x+16, y: y+16, w: 34, h: 22, radius: 6,
          fill: color(0.45,0.87,1,0.16), stroke: color(0.45,0.87,1,0.55))
  text(context, String(format: "%02d", Int((x - 60) / 285) + 1), x: x+25, y: y+20,
       size: 10, foreground: color(0.72,0.92,1), weight: "AvenirNext-DemiBold")
  text(context, title, x: x+16, y: y+61, size: 20,
       foreground: color(0.96,0.98,1), weight: "AvenirNext-DemiBold")
  text(context, detail, x: x+16, y: y+91, size: 12,
       foreground: color(0.71,0.82,0.94))
}

func drawToken(_ context: CGContext, x: CGFloat, y: CGFloat) {
  let center = point(x, y)
  let space = CGColorSpaceCreateDeviceRGB()
  let stops = [color(0.20,0.92,0.86,0.30), color(0.20,0.92,0.86,0.0)] as CFArray
  let gradient = CGGradient(colorsSpace: space, colors: stops, locations: [0, 1])!
  context.drawRadialGradient(gradient, startCenter: center, startRadius: 0,
                             endCenter: center, endRadius: 40, options: [])
  let s: CGFloat = 13
  polygon(context, [(x,y-s),(x+s,y-s/2),(x,y),(x-s,y-s/2)], color(0.68,1,0.96), stroke: color(0.9,1,1), lineWidth: 1)
  polygon(context, [(x-s,y-s/2),(x,y),(x,y+s),(x-s,y+s/2)], color(0.12,0.73,0.75), stroke: color(0.63,1,0.95), lineWidth: 1)
  polygon(context, [(x,y),(x+s,y-s/2),(x+s,y+s/2),(x,y+s)], color(0.22,0.55,0.87), stroke: color(0.63,1,0.95), lineWidth: 1)
}

let blocks: [(CGFloat, String, String, (CGColor, CGColor, CGColor))] = [
  (60, "Capture", "eligible allocation calls", (color(0.20,0.42,0.76), color(0.12,0.26,0.48), color(0.08,0.18,0.34))),
  (345, "Model", "size · site · lifetime", (color(0.15,0.56,0.64), color(0.08,0.34,0.43), color(0.06,0.25,0.32))),
  (630, "Replay", "system + candidates", (color(0.48,0.36,0.76), color(0.29,0.22,0.52), color(0.19,0.14,0.37))),
  (915, "Validate", "measure the real app", (color(0.64,0.43,0.21), color(0.40,0.27,0.12), color(0.29,0.18,0.08)))
]

for frame in 0..<frameCount {
  let bitmap = CGContext(data: nil, width: width, height: height, bitsPerComponent: 8,
                         bytesPerRow: 0, space: CGColorSpaceCreateDeviceRGB(),
                         bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
  bitmap.setAllowsAntialiasing(true)
  bitmap.setShouldAntialias(true)
  let background = CGGradient(colorsSpace: CGColorSpaceCreateDeviceRGB(),
      colors: [color(0.025,0.055,0.11), color(0.055,0.09,0.18)] as CFArray,
      locations: [0,1])!
  bitmap.drawLinearGradient(background, start: point(0,0), end: point(CGFloat(width),CGFloat(height)), options: [])

  // Perspective grid gives the canvas depth without competing with the system map.
  bitmap.saveGState()
  bitmap.setStrokeColor(color(0.56,0.72,0.95,0.075))
  bitmap.setLineWidth(1)
  for offset in stride(from: -300, through: 1800, by: 48) {
    bitmap.beginPath(); bitmap.move(to: point(CGFloat(offset), 150)); bitmap.addLine(to: point(CGFloat(offset-180), 420)); bitmap.strokePath()
  }
  for row in stride(from: 325, through: 420, by: 24) {
    bitmap.beginPath(); bitmap.move(to: point(0, CGFloat(row))); bitmap.addLine(to: point(CGFloat(width), CGFloat(row))); bitmap.strokePath()
  }
  bitmap.restoreGState()

  text(bitmap, "FRAGMENTX   /   WORKLOAD LOOP", x: 60, y: 37, size: 12,
       foreground: color(0.38,0.88,0.91), weight: "AvenirNext-DemiBold")
  text(bitmap, "Observe  ·  Evaluate  ·  Validate", x: 60, y: 63, size: 25,
       foreground: color(0.96,0.98,1), weight: "AvenirNext-DemiBold")

  // Shared trace path, with a small moving isometric data packet.
  bitmap.setStrokeColor(color(0.56,0.69,0.88,0.72))
  bitmap.setLineWidth(2)
  bitmap.beginPath(); bitmap.move(to: point(250, 154)); bitmap.addLine(to: point(1190, 154)); bitmap.strokePath()
  for x in [285.0, 570.0, 855.0, 1140.0] {
    bitmap.setFillColor(color(0.47,0.88,0.87,0.85))
    bitmap.fillEllipse(in: CGRect(x: x-3, y: CGFloat(height)-157, width: 6, height: 6))
  }

  let phase = Double(frame) / Double(frameCount)
  let pulseX = CGFloat(220 + phase * 1000)
  drawToken(bitmap, x: pulseX, y: 154)

  let active = min(3, frame / (frameCount / 4))
  for (index, block) in blocks.enumerated() {
    drawBlock(bitmap, x: block.0, title: block.1, detail: block.2,
              palette: block.3, active: index == active)
  }

  rounded(bitmap, x: 60, y: 350, w: 1320, h: 38, radius: 9,
          fill: color(0.035,0.075,0.14,0.95), stroke: color(0.25,0.37,0.56,0.65))
  text(bitmap, "SERIAL TRACE REPLAY   /   MEASURED RESULTS MAY REGRESS", x: 82, y: 362,
       size: 11, foreground: color(0.65,0.74,0.87), weight: "AvenirNext-DemiBold")

  let image = bitmap.makeImage()!
  let png = NSBitmapImageRep(cgImage: image).representation(using: .png, properties: [:])!
  let filename = String(format: "frame-%03d.png", frame)
  try png.write(to: output.appendingPathComponent(filename), options: .atomic)
}

print("Wrote \(frameCount) frames to \(output.path)")
