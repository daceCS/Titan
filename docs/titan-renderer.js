/**
 * Draw the Titan globe from the orbital explorer on a transparent HTML canvas.
 * Load as a regular browser script. No libraries or texture downloads are needed.
 *
 * const drawTitan = createTitanRenderer(document.querySelector("canvas"));
 * drawTitan({ yaw: 0, pitch: 0.71, distance: 3.18 });
 *
 * Angles are radians. Distance is measured from Titan's center in Titan radii.
 * Set canvas.width and canvas.height to the desired output resolution.
 */
const createTitanRenderer = (() => {
  const TAU = 2 * Math.PI;
  const width = 1280, height = 640; // Equirectangular surface texture dimensions.
  const sun = [-0.791, 0.482, 0.376];
  const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));
  const mix = (a, b, t) => a + (b - a) * t;

  function smooth(lo, hi, value) {
    const t = clamp((value - lo) / (hi - lo), 0, 1);
    return t * t * (3 - 2 * t);
  }

  // Repeatable, smoothly interpolated noise in a 32 × 32 × 32 lattice.
  let seed = 19273;
  const lattice = Float32Array.from({ length: 32 ** 3 }, () => {
    seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
    return seed / 4294967296;
  });

  function noise(x, y, z) {
    const i = Math.floor(x), j = Math.floor(y), k = Math.floor(z);
    const a = smooth(0, 1, x - i), b = smooth(0, 1, y - j), c = smooth(0, 1, z - k);
    const x0 = i & 31, x1 = (i + 1) & 31;
    const y0 = (j & 31) * 32, y1 = ((j + 1) & 31) * 32;
    const z0 = (k & 31) * 1024, z1 = ((k + 1) & 31) * 1024;
    const low = mix(mix(lattice[z0+y0+x0], lattice[z0+y0+x1], a),
                    mix(lattice[z0+y1+x0], lattice[z0+y1+x1], a), b);
    const high = mix(mix(lattice[z1+y0+x0], lattice[z1+y0+x1], a),
                     mix(lattice[z1+y1+x0], lattice[z1+y1+x1], a), b);
    return mix(low, high, c);
  }

  function fractal(x, y, z) {
    return 0.48 * noise(x, y, z)
         + 0.27 * noise(2.1*x + 3, 2.1*y, 2.1*z)
         + 0.15 * noise(4.3*x, 4.3*y + 7, 4.3*z)
         + 0.07 * noise(8.7*x, 8.7*y, 8.7*z + 2)
         + 0.03 * noise(18*x, 18*y, 18*z);
  }

  // Overlapping ellipses define the northern seas. Noise shapes the coastlines.
  // Each row gives center x/z, two semiaxes and rotation on the polar plane.
  const seas = [
    [-.23,.49,.167,.086,-.74], [-.122,.437,.105,.048,-.15],
    [-.048,.37,.133,.072,-.89], [.048,.291,.04,.078,.39],
    [-.19,.53,.029,.098,.48], [.24,.22,.121,.064,.22],
    [.322,.272,.063,.073,-.60], [.391,.31,.096,.034,.59],
    [-.29,-.03,.10,.058,.28], [.04,-.23,.072,.042,.80]
  ].map(([x,z,rx,rz,angle]) => ({ x,z,rx,rz,cos:Math.cos(angle),sin:Math.sin(angle) }));

  function buildSurface() {
    const texture = new Uint8Array(width * height * 4);
    for (let row = 0; row < height; row++) {
      const latitude = Math.PI * ((row + 0.5) / height - 0.5);
      const y = Math.sin(latitude), radius = Math.cos(latitude);
      for (let col = 0; col < width; col++) {
        const longitude = TAU * ((col + 0.5) / width - 0.5);
        const x = Math.sin(longitude) * radius, z = Math.cos(longitude) * radius;
        const broad = fractal(3*x + 4, 3*y, 3*z);
        const local = fractal(7*x, 7*y + 9, 7*z);
        const relief = fractal(12*x + 4*broad, 12*y + 3*local, 12*z + 3*broad);
        const grain = noise(130*x, 130*y, 130*z);
        const ridges = (1 - Math.abs(2*fractal(30*x + 6*relief, 30*y, 30*z + 6*local) - 1)) ** 8;

        let water = 0, coast = 0;
        if (y > 0.62) {
          const px = x + (local-.5)*.23 + (relief-.5)*.11 + (grain-.5)*.013;
          const pz = z + (broad-.5)*.22 + (fractal(16*x + 2, 16*y, 16*z)-.5)*.12;
          let shore = 9;
          for (const sea of seas) {
            const dx = px - sea.x, dz = pz - sea.z;
            const u = (dx*sea.cos + dz*sea.sin) / sea.rx;
            const v = (dz*sea.cos - dx*sea.sin) / sea.rz;
            shore = Math.min(shore, u*u + v*v);
          }
          shore += (fractal(45*x + 3*local, 45*y, 45*z)-.5)*1.8;
          const branch = Math.abs(fractal(9*x + 2.5*relief, 9*y + local, 9*z + 2*broad)-.5);
          const channels = (1-smooth(.003,.024,branch)) * (1-smooth(1,6.5,shore));
          water = Math.max(1-smooth(.91,1.03,shore), .82*channels);
          coast = (1-smooth(.97,1.21,shore)) * (1-water);
        }

        const dune = (1-Math.abs(y))*.5*(.5+.5*Math.sin(115*(z+.18*x)+30*broad+4*local));
        const tone = (broad-.5)*73 + (local-.5)*46 + (relief-.5)*57 + (grain-.5)*9
                   + 14*ridges - 11*dune + 9*coast;
        const p = 4 * (row * width + col);
        texture[p]   = mix(186+tone,     46+6*relief, water);
        texture[p+1] = mix(123+tone*.86, 44+4*relief, water);
        texture[p+2] = mix(66+tone*.60,  39+4*relief, water);
        texture[p+3] = 255*water; // Material mask for specular reflections.
      }
    }
    return texture;
  }

  let texture;
  return function createTitanRenderer(canvas) {
    const ctx = canvas.getContext("2d", { alpha: true });
    if (!ctx) throw new Error("Titan requires a 2D canvas context.");
    if (!texture) texture = buildSurface();
    let frame;

    return function drawTitan({yaw=0, pitch=.71, distance=3.18} = {}) {
      if (![yaw,pitch,distance].every(Number.isFinite) || distance <= Math.sqrt(1.091)) {
        throw new RangeError("Use finite camera values and a distance greater than 1.045 Titan radii.");
      }
      const w = canvas.width, h = canvas.height;
      if (!w || !h) return;
      if (!frame || frame.width !== w || frame.height !== h) frame = ctx.createImageData(w,h);
      const pixels = frame.data;
      pixels.fill(0);

      const sy = Math.sin(yaw), cy = Math.cos(yaw), sp = Math.sin(pitch), cp = Math.cos(pitch);
      const ox = sy*cp*distance, oy = sp*distance, oz = cy*cp*distance;
      const focal = Math.min(1.30*h, .99*w);
      for (let row = 0; row < h; row++) {
        const v = (h*.5 - row - .5) / focal;
        const dy = -sp + cp*v;
        for (let col = 0; col < w; col++) {
          const u = (col + .5 - w*.5) / focal;
          const dx = -sy*cp - sy*sp*v + cy*u;
          const dz = -cy*cp - cy*sp*v - sy*u;
          const rayLength2 = dx*dx + dy*dy + dz*dz;
          const alongRay = -(ox*dx + oy*dy + oz*dz);
          const impact2 = distance*distance - alongRay*alongRay/rayLength2;
          if (alongRay <= 0 || impact2 >= 1.091) continue;

          // Intersect the unit sphere. For rays in the outer haze, use closest approach.
          const t = (alongRay - Math.sqrt(Math.max(0,(1-impact2)*rayLength2))) / rayLength2;
          const x = ox + dx*t, y = oy + dy*t, z = oz + dz*t;
          const solar = x*sun[0] + y*sun[1] + z*sun[2];
          const day = smooth(-.32,.60,solar), p = 4*(row*w+col);

          if (impact2 > 1) {
            const altitude = Math.sqrt(impact2)-1;
            const amber = Math.exp(-altitude/.010);
            const blue = Math.exp(-((altitude-.014)**2)/.000063);
            const gain = .07+.93*day;
            const redGlow = gain*(234*amber+46*blue);
            const greenGlow = gain*(158*amber+94*blue);
            const blueGlow = gain*(94*amber+147*blue);
            // Straight alpha preserves the original glow over the explorer's #05070b sky.
            const alpha = Math.min(1,Math.max(redGlow/250,greenGlow/248,blueGlow/244));
            pixels[p] = 5+redGlow/alpha; pixels[p+1] = 7+greenGlow/alpha;
            pixels[p+2] = 11+blueGlow/alpha; pixels[p+3] = 255*alpha;
            continue;
          }

          // Convert the surface normal to longitude/latitude and sample across the seam.
          const tx = (Math.atan2(x,z)/TAU+.5)*width-.5;
          const ty = clamp((Math.asin(clamp(y,-1,1))/Math.PI+.5)*height-.5,0,height-1.001);
          const ix = Math.floor(tx), iy = Math.floor(ty), fx = tx-ix, fy = ty-iy;
          const left = 4*(iy*width+(ix+width)%width);
          const right = 4*(iy*width+(ix+1+width)%width), stride = width*4;
          const facing = Math.sqrt(Math.max(0,1-impact2));
          const haze = .055+.19*(1-smooth(.22,.81,Math.abs(y)))+.72*(1-facing)**2.1;
          const light = .075+.99*Math.max(0,solar)**.60;
          const edge = smooth(.70,1,1-facing)*day;
          const raySun = (dx*sun[0]+dy*sun[1]+dz*sun[2])/Math.sqrt(rayLength2);
          const halfway = (solar+facing)/Math.sqrt(Math.max(.01,2-2*raySun));
          const glint = (texture[left+3]/255)*day*67*clamp(halfway,0,1)**95;

          for (let k = 0; k < 3; k++) {
            const surface = mix(mix(texture[left+k],texture[right+k],fx),
                                mix(texture[left+stride+k],texture[right+stride+k],fx),fy);
            const air = k === 0 ? 10+246*day : k === 1 ? 9+159*day : 15+66*day;
            pixels[p+k] = mix(surface*light+glint,air,haze) + edge*(k === 2 ? 72 : k === 1 ? 34 : 4);
          }
          pixels[p+3] = 255;
        }
      }
      ctx.putImageData(frame,0,0);
    };
  };
})();
