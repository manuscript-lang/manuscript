+++
title = "Images"
weight = 11
+++

# Images

Decode, change and encode PNG, JPEG, BMP and PPM images with the standard library. PNG uses the runtime’s compression service.

## Build, encode, decode and resize

Save as `picture.ms`. An `Image` is a width, a height, a color mode and one flat list of bytes, so `pixel` takes `(x, y)` and `set_pixel` also takes an `Rgba`. `new_image` starts black. `Image.encode` returns the file bytes you write with `write_file`; `decode_image` detects the format from the bytes.

<!-- manuscript-example: {"mode":"run","stdout":"4x2 -> 2x1\n255 0 0\n"} -->
```manuscript
import (
    ColorMode,
    ImageFormat,
    Rgba,
    decode_image,
    new_image
) from "@std/image/image.ms"

fn main() Void! {
    var picture = new_image(4, 2, ColorMode.Rgb)?
    picture.set_pixel(1, 0, Rgba(255, 0, 0, 255))

    png := picture.encode(ImageFormat.Png)?
    back := decode_image(png)?
    small := back.resize(2, 1)?
    print(f"{back.width}x{back.height} -> {small.width}x{small.height}")

    red := ok_or(back.pixel(1, 0), Error("pixel is outside the image", kind: "EINVAL"))?
    print(f"{red.red} {red.green} {red.blue}")
}
```

- `crop`, `flip_horizontal`, `flip_vertical`, `rotate90`, `convert` (between gray, RGB and RGBA) and `resize` return a new image.
- Decoding untrusted files is safe: malformed data is an `EBADMSG` error, and `decode_image(bytes, max_pixels)` rejects an image over the limit before allocating its decoded pixel buffer.
- `image.encode_jpeg(JpegOptions(...))` sets JPEG quality.
