// Renders the built-in simple item icons to the PNGs that go into qssm.pak.
// macOS, from the repository root: swift Misc/simpleitems/export.swift
// Then rebuild the pak: bash Misc/qssm_pak/build.sh
import AppKit

let source = "Misc/simpleitems", target = "Misc/qssm_pak/textures/simpleitems", size = 256

try FileManager.default.createDirectory(atPath: target, withIntermediateDirectories: true)
for file in try FileManager.default.contentsOfDirectory(atPath: source).sorted() where file.hasSuffix(".svg") {
	guard let image = NSImage(contentsOfFile: "\(source)/\(file)"),
		let bitmap = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: size, pixelsHigh: size,
			bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
			colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)?.retagging(with: .sRGB)
	else { fatalError("can't render \(file)") }
	NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: bitmap)
	image.draw(in: NSRect(x: 0, y: 0, width: size, height: size))
	NSGraphicsContext.current?.flushGraphics()
	let png = bitmap.representation(using: .png, properties: [:])!
	try png.write(to: URL(fileURLWithPath: "\(target)/\(file.dropLast(4)).png"))
}
