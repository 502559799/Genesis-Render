"""Build the offline mobile media acceptance fixture from the engine's own sample."""
import argparse
import io
import json
from pathlib import Path
import subprocess

from genesis_pack import write_package


ROOT = Path(__file__).resolve().parents[1]
SAMPLE = ROOT / "assets/media/sample.mp4"
SCENE = "scenes/main.scene.json"
SCRIPT = b"""
local clip, tonePlayed
function start()
    clip = world:find('Clip'):get('Video')
end
function tick()
    local area = renderer.safe_area
    local w, h = area.width, area.height
    local cx = area.left + w / 2
    local s = math.min(w/640, h/360)
    local y = area.top + (h-360*s)/2
    clip.size = 448*s
    clip.screen_position = vec3(cx-224*s, y+36*s, 0)
    game_ui:begin()
    local text = string.format('GENESIS   /   MEDIA       %03d   /   090      %.2f s', clip.frame_id+1, clip.position)
    if clip.last_error ~= '' then text = clip.last_error end
    game_ui:label(text, cx, y+8*s, 16*s, color(.7,.94,1,1), 'center')
    local function button(i,id,title)
        return game_ui:button(id,title,cx+(i*116-228)*s,y+300*s,108*s,44*s)
    end
    if button(0,'play',clip.playing and 'Pause' or 'Play') then clip.playing = not clip.playing end
    if button(1,'mute',clip.audio_enabled and 'Mute' or 'Unmute') then clip.audio_enabled = not clip.audio_enabled end
    if button(2,'seek','Seek 1s') then clip.frame_id = 30 end
    if button(3,'rate',clip.speed == 1 and '2x' or '1x') then clip.speed = clip.speed == 1 and 2 or 1 end
end
__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {playing=clip.playing, sound=clip.audio_enabled, rate=clip.speed, pts=clip.position,
                cursor=clip.frame_id, frames=clip.uploaded_frames, audio=clip.has_audio,
                width=clip.width, height=clip.height, error=clip.last_error, tone=tonePlayed}
    end
}
"""


def make_sample(out, *, extras=True):
    clip = dict(video=dict(path="media/clip.gvid.json", loop=True, audio_enabled=True,
                           screen_space=True, size=448, volume=.4))
    entities = [dict(name="Camera", components={"camera": {"active": True, "clear_color": [.02, .04, .08, 1]}}),
                dict(name="Clip", components=clip),
                dict(name="Controls", components={"script": {"path": "scripts/main.lua", "language": "lua"}})]
    entries = {"media/clip.gvid.json": b'{"source":"sample.mp4"}',
               "media/sample.mp4": SAMPLE.read_bytes(), "scripts/main.lua": SCRIPT}
    if extras:
        from PIL import Image, ImageDraw
        image = Image.new("RGBA", (128, 128))
        draw = ImageDraw.Draw(image)
        draw.ellipse((4, 4, 124, 124), fill=(54, 214, 199, 220))
        draw.polygon([(54, 36), (54, 92), (91, 64)], fill="white")
        for ext, kwargs in (("png", {"compress_level": 0}), ("webp", {"lossless": True})):
            stream = io.BytesIO()
            image.save(stream, format=ext, **kwargs)
            entries["textures/badge." + ext] = stream.getvalue()
        entries["audio/tone.flac"] = subprocess.check_output([
            "ffmpeg", "-v", "error", "-nostdin", "-f", "lavfi", "-i", "sine=frequency=660:duration=0.15",
            "-f", "flac", "-"], timeout=20)
        entries["scripts/main.lua"] = SCRIPT.replace(b"    game_ui:begin()", b"""    game_ui:begin()
    game_ui:image('textures/badge.png',cx-296*s,y+136*s,48*s,48*s)
    game_ui:image('textures/badge.webp',cx+248*s,y+136*s,48*s,48*s)
    if game_ui:button('tone','Tone',cx+237*s,y+196*s,70*s,38*s) then
        tonePlayed = audio:playFile('audio/tone.flac') > 0
    end""")
    entries[SCENE] = json.dumps(dict(name="Genesis Media", render={"skybox": False, "ibl": False},
                                     entities=entities)).encode()
    manifest = dict(name="Genesis Media", scene=SCENE, script_language="lua",
                    files=[dict(path=k, size=len(v)) for k, v in entries.items()])
    write_package(out, manifest, entries.items())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-o", "--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists() or args.output.suffix != ".gpkg":
        parser.error("Choose a new .gpkg path for the sample")
    make_sample(args.output)
