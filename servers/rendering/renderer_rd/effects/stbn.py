"""Build the original 64 x 64 x 64 rank-noise atlas for mobile tonemapping.

Each relaxation removes a toroidal spatial tent average and the same pixel's
temporal tent average. Ranking each slice again restores a uniform marginal.
Integer arithmetic and a fixed xorshift seed make all builds byte-identical.
"""


def make_atlas():
    side = 64
    area = side * side
    frames = 64
    values = []
    state = 0x9E3779B9
    for i in range(area * frames):
        state ^= (state << 13) & 0xFFFFFFFF
        state ^= state >> 17
        state ^= (state << 5) & 0xFFFFFFFF
        values.append(state >> 20)

    for _ in range(5):
        scores = []
        for t in range(frames):
            plane = values[t * area : (t + 1) * area]
            horizontal = [
                2 * v + plane[(i & ~63) + ((i - 1) & 63)] + plane[(i & ~63) + ((i + 1) & 63)]
                for i, v in enumerate(plane)
            ]
            prev = ((t - 1) % frames) * area
            following = ((t + 1) % frames) * area
            for i, v in enumerate(plane):
                spatial = 2 * horizontal[i] + horizontal[(i - side) % area] + horizontal[(i + side) % area]
                temporal = 2 * v + values[prev + i] + values[following + i]
                scores.append(32 * v - spatial - 4 * temporal)
        for start in range(0, len(values), area):
            for rank, index in enumerate(sorted(range(start, start + area), key=scores.__getitem__)):
                values[index] = rank

    return bytes(value >> 4 for value in values)
