// SPDX-License-Identifier: GPL-2.0-or-later
// Renders an illustration of Titan, Saturn's largest moon: an orange hazy globe
// lit from the upper left, with a glowing atmosphere. Used for the website
// and the app icon.
// usage: swift app/make_titan.swift out.png [size] [space]     the picture (with a starry sky if "space")
//        swift app/make_titan.swift out.iconset                the app icon, at every size an .icns needs
import Cocoa

let args = CommandLine.arguments
let outPath = args.count > 1 ? args[1] : "titan.png"

// Deterministic 3D value noise, summed over octaves.
func hash(_ x: Int, _ y: Int, _ z: Int) -> Double {
  var h = UInt32(truncatingIfNeeded: x &* 374761393 &+ y &* 668265263 &+ z &* 2147483647)
  h = (h ^ (h >> 13)) &* 1274126177
  h ^= h >> 16
  return Double(h) / Double(UInt32.max)
}
func smooth(_ t: Double) -> Double { t * t * (3 - 2 * t) }
func noise(_ x: Double, _ y: Double, _ z: Double) -> Double {
  let xi = Int(floor(x)), yi = Int(floor(y)), zi = Int(floor(z))
  let fx = smooth(x - floor(x)), fy = smooth(y - floor(y)), fz = smooth(z - floor(z))
  func l(_ a: Double, _ b: Double, _ t: Double) -> Double { a + (b - a) * t }
  let c00 = l(hash(xi, yi, zi), hash(xi + 1, yi, zi), fx)
  let c10 = l(hash(xi, yi + 1, zi), hash(xi + 1, yi + 1, zi), fx)
  let c01 = l(hash(xi, yi, zi + 1), hash(xi + 1, yi, zi + 1), fx)
  let c11 = l(hash(xi, yi + 1, zi + 1), hash(xi + 1, yi + 1, zi + 1), fx)
  return l(l(c00, c10, fy), l(c01, c11, fy), fz)
}
func fbm(_ x: Double, _ y: Double, _ z: Double) -> Double {
  var v = 0.0, a = 0.5, f = 1.0
  for _ in 0..<5 { v += a * noise(x * f, y * f, z * f); f *= 2.03; a *= 0.5 }
  return v
}
func mix(_ a: Double, _ b: Double, _ t: Double) -> Double { a + (b - a) * t }
func clamp(_ v: Double, _ lo: Double = 0, _ hi: Double = 1) -> Double { min(hi, max(lo, v)) }
func sstep(_ e0: Double, _ e1: Double, _ x: Double) -> Double { smooth(clamp((x - e0) / (e1 - e0))) }

func render(size: Int, space: Bool, radius R: Double) -> Data {
let w = size, h = size
let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: w, pixelsHigh: h, bitsPerSample: 8, samplesPerPixel: 4,
                           hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 32)!
let px = rep.bitmapData!

let light = { () -> (Double, Double, Double) in
  let v = (-0.62, 0.42, 0.66); let n = sqrt(v.0 * v.0 + v.1 * v.1 + v.2 * v.2); return (v.0 / n, v.1 / n, v.2 / n)
}()
let tilt = 0.35                                // axial tilt for the cloud bands

for j in 0..<h {
  for i in 0..<w {
    let x = (Double(i) + 0.5 - Double(w) / 2) / (Double(w) * R)
    let y = -(Double(j) + 0.5 - Double(h) / 2) / (Double(w) * R)
    let r = sqrt(x * x + y * y)
    var cr = 0.0, cg = 0.0, cb = 0.0, ca = 0.0

    if space {  // dark sky with a few stars
      let s = hash(i / 2, j / 2, 7)
      let star = s > 0.9985 ? (s - 0.9985) / 0.0015 : 0
      let v = 0.035 + 0.02 * (1 - Double(j) / Double(h))
      cr = v * 0.9 + star; cg = v * 0.95 + star; cb = v * 1.2 + star; ca = 1
    }

    // atmosphere glow just outside the disc (Titan's haze reaches far above the surface)
    if r >= 0.98 {
      let d = r - 1
      let lit = clamp(0.5 + 0.5 * (x * light.0 + y * light.1) / max(r, 0.001))
      let g = exp(-d * 9) * (0.25 + 0.75 * lit) * 0.9
      let a = clamp(g)
      cr = cr * (1 - a) + 1.0 * a; cg = cg * (1 - a) + 0.55 * a; cb = cb * (1 - a) + 0.12 * a
      ca = max(ca, a)
    }

    // the globe, with a soft edge
    let edge = 1 - sstep(1.0 - 1.5 / (Double(w) * R), 1.0 + 0.5 / (Double(w) * R), r)
    if edge > 0 {
      let rr = min(r, 0.9999)
      let z = sqrt(1 - rr * rr)
      let nx = x / max(r, 1e-6) * rr, ny = y / max(r, 1e-6) * rr
      // surface position, for the noise
      let sy = ny * cos(tilt) + z * sin(tilt)
      let lat = asin(clamp(sy, -1, 1))
      let warp = fbm(nx * 2.2 + 3.1, ny * 2.2 + 1.7, z * 2.2) - 0.5
      let bands = 0.5 + 0.5 * sin(lat * 9 + warp * 5)
      let cloud = fbm(nx * 4.5 + 11, ny * 4.5 + 5, z * 4.5 + 2)
      var tone = 0.55 + 0.30 * bands * 0.5 + 0.35 * (cloud - 0.5)
      tone = clamp(tone)
      // base colours of the orange haze, with a darker polar hood in the north
      var br = mix(0.62, 0.95, tone), bg = mix(0.34, 0.66, tone), bb = mix(0.10, 0.27, tone)
      let hood = sstep(0.62, 0.96, sy)
      br = mix(br, 0.42, hood * 0.7); bg = mix(bg, 0.22, hood * 0.7); bb = mix(bb, 0.07, hood * 0.7)

      let ndl = nx * light.0 + ny * light.1 + z * light.2
      let diffuse = sstep(-0.18, 0.85, ndl)          // soft terminator: haze scatters light past the edge
      let ambient = 0.035
      let shade = ambient + (1 - ambient) * pow(diffuse, 0.9)
      // haze brightens towards the limb on the lit side
      let limb = pow(1 - z, 2.4)
      let litLimb = limb * (0.35 + 0.65 * clamp(ndl + 0.3)) * 0.9
      var rC = br * shade + 1.00 * litLimb * 0.55
      var gC = bg * shade + 0.62 * litLimb * 0.55
      var bC = bb * shade + 0.16 * litLimb * 0.55
      // a faint warm glow on the night side from the haze
      rC += 0.05 * limb; gC += 0.022 * limb; bC += 0.004 * limb
      rC = clamp(rC); gC = clamp(gC); bC = clamp(bC)
      cr = cr * (1 - edge) + rC * edge
      cg = cg * (1 - edge) + gC * edge
      cb = cb * (1 - edge) + bC * edge
      ca = max(ca, edge)
    }

    let o = (j * w + i) * 4
    // premultiplied alpha for the transparent version
    px[o] = UInt8(clamp(space ? cr : cr * ca) * 255)
    px[o + 1] = UInt8(clamp(space ? cg : cg * ca) * 255)
    px[o + 2] = UInt8(clamp(space ? cb : cb * ca) * 255)
    px[o + 3] = UInt8(clamp(ca) * 255)
  }
}
return rep.representation(using: .png, properties: [:])!
}

if outPath.hasSuffix(".iconset") {
  try? FileManager.default.createDirectory(atPath: outPath, withIntermediateDirectories: true)
  for base in [16, 32, 128, 256, 512] {
    try! render(size: base, space: false, radius: 0.42).write(to: URL(fileURLWithPath: "\(outPath)/icon_\(base)x\(base).png"))
    try! render(size: base * 2, space: false, radius: 0.42).write(to: URL(fileURLWithPath: "\(outPath)/icon_\(base)x\(base)@2x.png"))
  }
} else {
  let size = args.count > 2 ? Int(args[2])! : 1200
  try! render(size: size, space: args.count > 3 && args[3] == "space", radius: 0.36).write(to: URL(fileURLWithPath: outPath))
  print("wrote \(outPath) \(size)x\(size)")
}
