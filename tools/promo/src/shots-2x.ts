import {buildTimeline, type Orbit, type Shot} from './timeline';

// The 2.0 promo (composition Promo2): what is new first, then the basics in a fast montage.
// `dur` and the beat fields are in beats of the 130 BPM music. Clips: prep2.sh (public/clips/v2-*.mp4).

const o = (yaw: number, elev: number, dist: number, lid: number): Orbit => ({yaw, elev, dist, lid});

const feature = (clip: string, from: Orbit, to: Orbit, caption: string, sub: string, extra: Partial<Shot> = {}): Shot => ({
	clip,
	dur: 8,
	from,
	to,
	caption,
	sub,
	...extra,
});

// Basics: hard cuts with a flash, a caption each.
const basic = (clip: string, yaw: number, elev: number, lid: number, caption: string, extra: Partial<Shot> = {}): Shot => ({
	clip,
	dur: 3,
	from: o(yaw, elev, 22, lid),
	to: o(yaw * 0.8, elev, 19.5, lid),
	caption,
	cut: true,
	...extra,
});

// The hook: gameplay from the first frame, the promise in one line.
const hook = (clip: string, yaw: number, elev: number, lid: number): Shot => ({
	clip,
	dur: 2,
	from: o(yaw, elev, 21, lid),
	to: o(yaw * 0.7, elev + 4, 18.5, lid),
	caption: 'YOUR 3DS CAN RECORD ITSELF',
	sub: 'Games, HOME Menu, both screens, with sound — no capture card',
	cut: true,
});

const SHOTS_2X: Shot[] = [
	hook('v2-hmk7', -30, 34, 130),
	hook('v2-hsmash', -22, 40, 135),
	hook('v2-hpoke', 0, 52, 145),
	{
		clip: 'v2-intro',
		dur: 8,
		from: o(0, 58, 30, 0),
		to: o(12, 36, 24, 120),
		lidFrames: [8, 58],
		spin: [-1.1, 0],
		screensOnAt: 58,
		caption: '3DS RECORDER 2.0',
		sub: 'The big update. Free.',
		noBadge: true,
	},
	feature('v2-design', o(-28, 34, 23, 120), o(-12, 40, 20.5, 128), 'ALL-NEW DESIGN', 'Every screen redone, easier to find your way'),
	feature('v2-led', o(-34, 32, 25, 128), o(-20, 38, 23, 135), 'YOUR LED. YOUR COLORS.', 'LED Studio: colour, pattern and brightness for every state', {dur: 6}),
	// Y + SELECT on every beat: a new screenshot each time (the slideshow changes on the beat)
	feature('v2-shots', o(-14, 36, 24, 130), o(-6, 44, 22, 135), 'SCREENSHOTS. Y + SELECT.', 'Both screens, in a blink — right in the Gallery', {
		snaps: [1, 2, 3, 4, 5, 6, 7],
		shift: [-3.6, 0, 0],
	}),
	feature('v2-gallery', o(-10, 56, 21, 130), o(-2, 50, 19.5, 130), 'ONE GALLERY FOR EVERYTHING', 'Recordings, clips and screenshots, by day', {dur: 6}),
	feature('v2-rfr', o(-34, 30, 24, 125), o(-16, 36, 23, 125), 'STARTED LATE? IT BEGINS EARLIER.', 'Record From Replay: a late recording starts with the last seconds', {
		lateRec: {press: 3},
		shift: [3.6, 0, 0],
	}),
	feature('v2-mic', o(-30, 30, 27, 125), o(-14, 38, 25, 130), 'TALK OVER YOUR GAME', "Your voice from the console's microphone", {
		mic: true,
		shift: [3.6, 0, 0],
	}),
	feature('v2-banner', o(0, 22, 21, 112), o(8, 26, 18.5, 112), 'A 3D BANNER ON THE HOME MENU', 'With its own sound', {
		dur: 6,
		sfx: {src: 'banner.wav', at: 0.5, volume: 0.9},
		noBadge: true,
	}),
	// half speed: the console's 30 fps recording on the console, the converter's Smooth 60 version on the phone
	{
		clip: 'v2-mk7raw',
		dur: 12,
		from: o(8, 30, 26, 120),
		to: o(18, 27, 24.5, 120),
		shift: [4.2, 0.6, 0],
		phone: true,
		phoneClip: 'v2-smooth',
		caption: 'SMOOTH 60',
		sub: 'Console: as recorded · Phone: Smooth 60 — the converter page fills in the missing frames',
	},
	basic('v2-mk7', -35, 32, 128, 'RECORD ANY GAME*', {footnote: true, kicker: 'AND, AS ALWAYS'}),
	basic('v2-smash', -26, 36, 128, 'BOTH SCREENS. WITH SOUND.'),
	basic('v2-poke', 0, 50, 140, 'MISSED IT? SAVE WHAT JUST HAPPENED.'),
	basic('v2-home', -20, 46, 135, 'ONE HOTKEY. ANYWHERE.'),
	basic('v2-dl', 18, 40, 128, 'STRAIGHT TO YOUR PHONE'),
	basic('v2-mk7b', -12, 42, 138, 'NO PC. NO CAPTURE CARD.'),
];

export const V2 = buildTimeline(SHOTS_2X, 13, 'v2-design', '2.0');
