#pragma once

#include <algorithm>
#include <vector>

// Union of clipped NDC rectangles. A sweep counts overlapping chunks once
// and keeps gaps between disconnected pools. Scratch capacity follows the
// largest visible set and is reused by subsequent views.
class WaterProjectedArea {
	struct Edge {
		double x, lo, hi;
		int delta;
	};
	struct Node {
		int count = 0;
		double length = 0;
	};
	std::vector<Edge> edges;
	std::vector<double> y;
	std::vector<Node> tree;

	void cover(int node, int lo, int hi, int start, int end, int delta) {
		if (lo >= end || hi <= start) return;
		if (start <= lo && hi <= end) {
			tree[node].count += delta;
		} else {
			const int mid = (lo + hi) / 2;
			cover(node * 2, lo, mid, start, end, delta);
			cover(node * 2 + 1, mid, hi, start, end, delta);
		}
		tree[node].length = tree[node].count ? y[hi] - y[lo] :
				hi - lo == 1 ? 0.0 : tree[node * 2].length + tree[node * 2 + 1].length;
	}

public:
	void clear() {
		edges.clear();
		y.clear();
	}
	void add(double left, double bottom, double right, double top) {
		left = std::max(-1.0, left);
		bottom = std::max(-1.0, bottom);
		right = std::min(1.0, right);
		top = std::min(1.0, top);
		if (right <= left || top <= bottom) return;
		edges.push_back({ left, bottom, top, 1 });
		edges.push_back({ right, bottom, top, -1 });
		y.push_back(bottom);
		y.push_back(top);
	}
	double fraction() {
		if (edges.empty()) return 0;
		if (edges.size() == 2) return (edges[1].x - edges[0].x) * (y[1] - y[0]) * 0.25;
		std::sort(edges.begin(), edges.end(), [](const Edge &a, const Edge &b) { return a.x < b.x; });
		std::sort(y.begin(), y.end());
		y.erase(std::unique(y.begin(), y.end()), y.end());
		tree.assign(y.size() * 4, {});
		double area = 0, previous = edges.front().x;
		for (const Edge &edge : edges) {
			area += (edge.x - previous) * tree[1].length;
			previous = edge.x;
			const int lo = std::lower_bound(y.begin(), y.end(), edge.lo) - y.begin();
			const int hi = std::lower_bound(y.begin(), y.end(), edge.hi) - y.begin();
			cover(1, 0, int(y.size()) - 1, lo, hi, edge.delta);
		}
		return std::clamp(area * 0.25, 0.0, 1.0);
	}
};
