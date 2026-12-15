# Rendavia logo

`rendavia_logo.blend` is the parametric logo: Geometry Nodes only, no scripts. Move the empties to change its shape.
`build.py` writes this file from scratch. The other scripts make the app icons from it.

## Usage

```sh
blender -b --factory-startup -P build.py -- rendavia_logo.blend rendavia_logo.png
magick rendavia_logo.png -filter Lanczos -resize 256x256 PNG32:../../assets/icon.png

blender -b --factory-startup rendavia_logo.blend -P svg_outline.py -- /var/tmp/outline.json
python3 svg_make.py /var/tmp/outline.json rendavia_logo.svg
cp rendavia_logo.svg ../../assets/icon.svg
python3 svg_make.py /var/tmp/outline.json ../../assets/logo.svg mark

rsvg-convert -w 2048 -h 2048 rendavia_logo.svg -o /var/tmp/icon2048.png
magick /var/tmp/icon2048.png -crop 1792x1792+128+128 +repage -background '#f7f6f3' -flatten -filter Lanczos -resize 180x180 -alpha off PNG24:../../assets/touch-icon.png
```

## Dependencies

- Blender 5.3
- Python 3 with NumPy
- ImageMagick and librsvg (`rsvg-convert`)
