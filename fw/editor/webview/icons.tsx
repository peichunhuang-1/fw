// React SVG renderer for shared fw icon geometry (strict CSP safe, uniform 1.5px stroke).
import type { SVGProps } from "react";
import { ICON_SHAPES } from "../../shared/ui_icons";
import type { IconName, IconShape } from "../../shared/ui_icons";

export interface IconProps extends Omit<SVGProps<SVGSVGElement>, "width" | "height"> {
  name: IconName;
  size?: number;
}

function renderShape(s: IconShape, key: number) {
  switch (s.tag) {
    case "path":
      return <path key={key} d={s.d} fill={s.fill} stroke={s.stroke} />;
    case "line":
      return <line key={key} x1={s.x1} y1={s.y1} x2={s.x2} y2={s.y2} />;
    case "polyline":
      return <polyline key={key} points={s.points} />;
    case "polygon":
      return <polygon key={key} points={s.points} fill={s.fill} stroke={s.stroke} />;
    case "circle":
      return <circle key={key} cx={s.cx} cy={s.cy} r={s.r} fill={s.fill} stroke={s.stroke} />;
    case "rect":
      return (
        <rect key={key} x={s.x} y={s.y} width={s.width} height={s.height} rx={s.rx} fill={s.fill} stroke={s.stroke} />
      );
  }
}

export function Icon({ name, size = 16, className, ...rest }: IconProps) {
  const base = size <= 14 ? "ui-icon-sm" : "ui-icon";
  return (
    <svg
      width={size}
      height={size}
      viewBox="0 0 16 16"
      fill="none"
      stroke="currentColor"
      strokeWidth="1.5"
      strokeLinecap="round"
      strokeLinejoin="round"
      aria-hidden="true"
      className={className ? `${base} ${className}` : base}
      {...rest}
    >
      {ICON_SHAPES[name].map(renderShape)}
    </svg>
  );
}
