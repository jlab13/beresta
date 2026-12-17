// Makes the macOS app icon from the platform-neutral artwork (assets/icon.png: the object alone on
// a transparent background): the artwork on a warm tile of Apple's icon grid (824 of 1024 points,
// continuous corners), written at every size of AppIcon.appiconset.
//   swift apps/macos/make-icon.swift assets/icon.png apps/macos/Beresta/Resources/Assets.xcassets/AppIcon.appiconset
import AppKit

let args = CommandLine.arguments
guard args.count == 3, let art = NSImage(contentsOfFile: args[1]) else {
	FileHandle.standardError.write("usage: make-icon.swift <artwork.png> <AppIcon.appiconset>\n".data(using: .utf8)!)
	exit(2)
}

func render(_ px: Int) -> Data {
	let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: px, pixelsHigh: px, bitsPerSample: 8, samplesPerPixel: 4,
		hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
	rep.size = NSSize(width: 1024, height: 1024)
	NSGraphicsContext.saveGraphicsState()
	NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
	NSGraphicsContext.current!.imageInterpolation = .high

	// the tile: Apple's grid, with the system icons' drop shadow
	let tile = NSRect(x: 100, y: 100, width: 824, height: 824)
	let shape = NSBezierPath(roundedRect: tile, xRadius: 185, yRadius: 185)
	NSGraphicsContext.saveGraphicsState()
	let shadow = NSShadow()
	shadow.shadowColor = NSColor.black.withAlphaComponent(0.30)
	shadow.shadowOffset = NSSize(width: 0, height: -10)
	shadow.shadowBlurRadius = 20
	shadow.set()
	NSColor(srgbRed: 0.93, green: 0.66, blue: 0.33, alpha: 1).setFill()
	shape.fill()
	NSGraphicsContext.restoreGraphicsState()

	// warm amber, lighter at the top, as if lit from above
	let gradient = NSGradient(colors: [
		NSColor(srgbRed: 0.99, green: 0.84, blue: 0.55, alpha: 1),
		NSColor(srgbRed: 0.91, green: 0.58, blue: 0.27, alpha: 1),
	])!
	gradient.draw(in: shape, angle: -90)
	// a thin light rim along the top edge
	NSGraphicsContext.saveGraphicsState()
	shape.addClip()
	NSColor.white.withAlphaComponent(0.25).setStroke()
	let rim = NSBezierPath(roundedRect: tile.insetBy(dx: 1.5, dy: 1.5), xRadius: 184, yRadius: 184)
	rim.lineWidth = 3
	rim.stroke()
	NSGraphicsContext.restoreGraphicsState()

	// the artwork, with a soft shadow of its own
	NSGraphicsContext.saveGraphicsState()
	let artShadow = NSShadow()
	artShadow.shadowColor = NSColor(srgbRed: 0.35, green: 0.18, blue: 0.05, alpha: 0.45)
	artShadow.shadowOffset = NSSize(width: 0, height: -12)
	artShadow.shadowBlurRadius = 24
	artShadow.set()
	let side: CGFloat = 760
	art.draw(in: NSRect(x: 512 - side / 2, y: 512 - side / 2 - 4, width: side, height: side), from: .zero, operation: .sourceOver,
		fraction: 1)
	NSGraphicsContext.restoreGraphicsState()

	NSGraphicsContext.restoreGraphicsState()
	return rep.representation(using: .png, properties: [:])!
}

let dir = URL(fileURLWithPath: args[2])
for (points, scale) in [(16, 1), (16, 2), (32, 1), (32, 2), (128, 1), (128, 2), (256, 1), (256, 2), (512, 1), (512, 2)] {
	let url = dir.appendingPathComponent("icon_\(points)x\(points)@\(scale)x.png")
	try! render(points * scale).write(to: url)
}
