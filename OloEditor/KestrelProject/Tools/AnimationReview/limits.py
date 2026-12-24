"""What a movement may do before a player sees it (#1748). Written before the first run: change a number only with a reason beside it.

Each limit has two numbers. Up to the first a measure is good, beyond the second it looks wrong, between them it is a
small fault. The numbers come from what a person's joints do, from how fast a hand, a head or a step goes, and from what
an eye sees at a person 1.8 m tall who fills a third of the picture (one pixel there is about 5 mm).
"""

LIMITS = {
    # On the snow. A thing that stands in the snow stands still in it.
    "pole slides cm": (3, 8, "a planted pole's point, from where it went in to where it comes out"),
    "boot slides cm": (2, 6, "heel or ball of a boot while it carries, summed over one step"),
    "ski sideways m/s": (.10, .35, "a ski that is not turning goes along itself: sideways speed below walking pace of the skier"),
    "ski back cm": (5, 15, "a ski that slides backwards in one step on level snow"),
    "ski off its way deg": (20, 40, "both skis' middle against the way of travel, faster than 1 m/s; a skidded turn of the 1950s is 20 to 35"),
    "under the snow cm": (1.0, 3.0, "the lowest point of a boot or a ski; soft snow takes a centimetre"),
    "above the snow cm": (1.0, 3.0, "the lowest point of all that should carry; its shadow comes loose at 3 cm"),
    "body in the snow cm": (6, 12, "somebody lying presses a dent; the middle of the trunk is 12 cm in"),
    "body over the snow cm": (2, 5, "somebody lying or sitting in it: the lowest point of the body"),
    # Between two pictures at 60 a second. 1.5 cm more than the picture before is 54 m/s2: a flicked hand has that, a hip never.
    "jump of a hand cm": (1.5, 4.0, "second difference of hands, pole points and ski ends"),
    "jump of the body cm": (.5, 1.5, "second difference of hips, chest, head and boots"),
    "jump of a turn deg": (4, 12, "second difference of any joint's turn"),
    # A person's joints, degrees.
    "knee bend": (135, 150, "heel to thigh is 150"),
    "knee over-straight": (0, 4, "the shin ahead of the thigh's line"),
    "shin twist": (35, 50, "toes against the knee's own direction, the knee bent"),
    "boot forward lean": (35, 45, "the shin over the toes in a leather boot"),
    "boot back lean": (15, 30, "the shin behind square; free ankles point to 50 on foot"),
    "boot sideways": (15, 25, "the shin against the boot's sole to the side"),
    "hip bend": (115, 130, "the thigh to the trunk"),
    "hip back": (20, 35, "the thigh behind the pelvis"),
    "legs apart": (40, 50, "one thigh to the side of the pelvis"),
    "legs crossed": (20, 30, "one thigh past the middle"),
    "trunk bow": (60, 80, "the chest forward of the pelvis"),
    "trunk back": (25, 35, "the chest behind the pelvis"),
    "trunk side": (30, 40, "the chest to the side of the pelvis"),
    "trunk twist": (40, 55, "the chest turned against the pelvis"),
    "head turn": (70, 85, "the head turned against the chest"),
    "head down": (50, 65, "the chin to the chest"),
    "head up": (55, 70, "the head back"),
    "head side": (35, 45, "an ear to the shoulder"),
    "elbow bend": (140, 152, "the forearm on the upper arm"),
    "elbow over-straight": (0, 4, ""),
    "arm back": (50, 65, "the upper arm behind the trunk"),
    "wrist bend": (60, 80, "the hand against the forearm"),
    # Through one another, measured on the shipped body's own surface.
    "limb in body cm": (1.5, 4.0, "a hand or forearm in the trunk, the head or a leg; clothes give 1.5"),
    "leg in leg cm": (1.5, 4.0, "a thigh or a shin in the other one"),
    "pole in body cm": (.5, 2.0, "a pole's shaft in the trunk, the head or a leg"),
    "ski in ski cm": (.5, 2.0, "a ski through the other one or through the other boot"),
    # How fast. Against the body, in real seconds.
    "hand m/s": (3.5, 6, "a wave is 2, a pole flick 3, an arm thrown up in a fall 6"),
    "head turns deg/s": (300, 500, "a quick look is 300"),
    "trunk turns deg/s": (180, 320, "a quick turn of the shoulders is 200"),
    "hips up or down m/s": (.9, 1.6, "standing up fast is 0.9"),
    "steps a second": (2.2, 3.0, "walking 1.8, hurrying 2.2, a run 3; on skis a slide is slower still"),
    "clip faster": (1.3, 1.7, "a clip's own time against the time it is played in"),
    "clip slower": (1.3, 1.7, "the same the other way"),
    # Weight. Where the weight presses on the snow, against what stands there.
    "off balance cm": (6, 15, "the weight's line, turning and speeding up included, beside the boots and skis; 15 needs a hand"),
    "falls faster than g": (1.05, 1.25, "down, times the earth's pull"),
    # In the running game only (played.py), where the whole person is put somewhere sixty times a second.
    "whole person turns deg/s": (120, 180, "a swing to a stop turns a skier by 90 to 120 in a second"),
    "slides backwards s": (.1, .4, "faster than 1 m/s with the skis more than 100 degrees off the way"),
    "off an even way cm": (5, 10, "between two pictures of a film with 20 a second: 10 is four times the earth's pull"),
    "fastest m/s": (13.0, 14.6, "nobody skis faster than 14.5 (kFastestSkiing); 17.4 is where the game holds a jump back"),
    "in one place s": (.2, 1.0, "two people whose boots are less than 30 cm apart"),
    # Many at once.
    "same pose beside % ": (8, 20, "of neighbours within 1.7 m who play one movement within a twentieth of each other; in a film of the game, of whom no part is 10 cm apart"),
}


def verdict(name, value):
    """0 good, 1 a small fault, 2 looks wrong."""
    good, bad = LIMITS[name][:2]
    return 0 if value <= good else 1 if value <= bad else 2
