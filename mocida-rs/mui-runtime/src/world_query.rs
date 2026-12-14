//! Per-listener perception and environment queries in the XZ plane.
//! Coordinates and radii use scene units. Time is simulation time in seconds.
//! Callers supply visibility, clearance and routing tests from their scene.

pub type Point = [f32; 2];

fn valid(p: Point) -> bool {
    p[0].is_finite() && p[1].is_finite()
}

fn distance(a: Point, b: Point) -> f32 {
    (a[0] - b[0]).hypot(a[1] - b[1])
}

/// Linear falloff for ranking concurrent noises. Apply obstruction and
/// listener sensitivity to the radius before ranking, once per emitter.
pub fn audibility(listener: Point, source: Point, intensity: f32, radius: f32) -> f32 {
    if !intensity.is_finite() || !radius.is_finite() || radius <= 0.0 {
        return 0.0;
    }
    (intensity.max(0.0) * (1.0 - distance(listener, source) / radius)).max(0.0)
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Intent {
    Patrol,
    Investigate(Point),
    Chase(Point),
}

/// One tracker per listener. A confirmed sighting outranks concurrent noise.
/// An urgent sound can trigger pursuit, but never reveals a hidden actor's
/// current position. Only new observations refresh the memory deadline.
#[derive(Debug, Clone, Copy, Default)]
pub struct Perception {
    last: Option<(Point, f32)>,
}

#[derive(Debug, Clone, Copy)]
pub struct Sound {
    pub origin: Point,
    pub urgent: bool,
}

impl Perception {
    pub fn update(
        &mut self,
        dt: f32,
        memory: f32,
        seen: Option<Point>,
        heard: Option<Sound>,
    ) -> Intent {
        let observation = seen
            .filter(|p| valid(*p))
            .map(|origin| Sound {
                origin,
                urgent: true,
            })
            .or_else(|| heard.filter(|s| valid(s.origin)));
        if let Some(Sound { origin, urgent }) = observation {
            self.last = Some((origin, memory.max(0.0)));
            return if urgent {
                Intent::Chase(origin)
            } else {
                Intent::Investigate(origin)
            };
        }
        if let Some((origin, remaining)) = &mut self.last {
            *remaining -= dt.max(0.0);
            if *remaining > 0.0 {
                return Intent::Investigate(*origin);
            }
        }
        self.last = None;
        Intent::Patrol
    }
}

/// Generate the focus plus two rings of candidate positions. Pass a path
/// cost in scene units, or None to exclude a point (walls, exits, no route).
/// Favor a clear view of the focus over a shorter approach. The stable
/// sample order breaks ties, so identical queries do not jitter.
pub fn investigate(
    listener: Point,
    focus: Point,
    spacing: f32,
    mut path_cost: impl FnMut(Point) -> Option<f32>,
    mut can_inspect: impl FnMut(Point, Point) -> bool,
) -> Option<Point> {
    if !valid(listener) || !valid(focus) || !spacing.is_finite() || spacing <= 0.0 {
        return None;
    }
    let mut best = None;
    let mut best_cost = f32::INFINITY;
    let mut test = |point: Point, offset: f32| {
        if let Some(travel) = path_cost(point).filter(|v| v.is_finite() && *v >= 0.0) {
            let occlusion = if can_inspect(point, focus) {
                0.0
            } else {
                3.0 * spacing
            };
            let cost = offset + travel * 0.3 + occlusion;
            if cost < best_cost {
                best_cost = cost;
                best = Some(point);
            }
            return cost;
        }
        f32::INFINITY
    };
    // No offset can improve on a clear straight-line path to the focus.
    if test(focus, 0.0) <= distance(listener, focus) * 0.3 {
        return Some(focus);
    }
    // Rotate both rings toward the listener for good approaches to thin doors.
    let angle = (listener[1] - focus[1]).atan2(listener[0] - focus[0]);
    for i in 0..8 {
        let (z, x) = (angle + i as f32 * std::f32::consts::FRAC_PI_4).sin_cos();
        for r in [spacing, spacing * 2.0] {
            test([focus[0] + x * r, focus[1] + z * r], r);
        }
    }
    best
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn noise_falloff_and_obstruction() {
        let ear = [0., 0.];
        let pos = [60., 80.];
        assert_eq!(audibility(ear, pos, 100., 200.), 50.);
        assert_eq!(audibility(ear, pos, 100., 90.), 0.);
        assert_eq!(audibility(ear, pos, 100., 0.), 0.);
        assert_eq!(audibility(ear, [f32::NAN, 0.], 100., 500.), 0.);
    }

    #[test]
    fn investigate_then_chase_then_search_and_forget() {
        let mut tracker = Perception::default();
        let sound = Sound {
            origin: [3., 4.],
            urgent: false,
        };
        let sight = [5., 7.];
        assert_eq!(
            tracker.update(0.1, 2., None, Some(sound)),
            Intent::Investigate(sound.origin)
        );
        assert_eq!(
            tracker.update(0.1, 2., Some(sight), Some(sound)),
            Intent::Chase(sight)
        );
        assert_eq!(
            tracker.update(1., 2., None, None),
            Intent::Investigate(sight)
        );
        assert_eq!(
            tracker.update(0., 2., None, None),
            Intent::Investigate(sight)
        );
        assert_eq!(tracker.update(1., 2., None, None), Intent::Patrol);
        let loud = Sound {
            urgent: true,
            ..sound
        };
        assert_eq!(
            tracker.update(0.1, 2., None, Some(loud)),
            Intent::Chase(sound.origin)
        );
    }

    #[test]
    fn query_respects_blockers_and_visibility() {
        let origin = [0., 0.];
        let ear = [100., 0.];
        let travel = |p| Some(distance(p, ear));
        assert_eq!(
            investigate(ear, origin, 10., travel, |_, _| true),
            Some(origin)
        );
        // Only the far ring has a view, and the center is inside a collider.
        let point = investigate(
            ear,
            origin,
            10.,
            |p| (p[0] >= 1.).then(|| distance(p, ear)),
            |p, _| p[0] > 15.,
        );
        assert_eq!(point, Some([20., 0.]));
        assert_eq!(investigate(ear, origin, 10., |_| None, |_, _| true), None);
    }
}
