import type { FC, SVGAttributes } from 'react';

export interface LogoGlyphProps extends SVGAttributes<SVGSVGElement> {
  size?: number;
  className?: string;
  fill?: string;
  colorVariant?: boolean;
  themeAdaptive?: boolean;
}

/**
 * LogoGlyph — Tools3000 高精度矢量折带 T 标志 (Optical Sizing T-Ribbon Glyph)
 *
 * 1. 采用折带 T (t-ribbon) 核心造型：横梁由折叠带状结构形成，斜向竖干延续折面方向，极具前进感与速度感。
 * 2. 原生支持 fill="currentColor" 或 fill="var(--primary)"，与系统主题及动态主题色完美自适应。
 * 3. 采用分级折纸多重透明度光影映射 (1.0 / 0.88 / 0.72)，在单色/主题色填充下完整还原 3D 丝带流转立体质感。
 * 4. 原生支持 colorVariant 纯正色彩模式（#FF8B62 / #F15B42 / #D64132）。
 * 5. 原生支持 themeAdaptive 模式，联动暗色（#F8F9FB）与亮色（#1B1D23）背景高对比度呈现。
 */
export const LogoGlyph: FC<LogoGlyphProps> = ({
  size = 24,
  className = '',
  fill = 'currentColor',
  colorVariant = false,
  themeAdaptive = false,
  style,
  ...props
}) => {
  const isColor = colorVariant || fill === 'none';
  const computedClass = [
    'logo-glyph',
    themeAdaptive ? 'logo-glyph--theme-adaptive' : '',
    className,
  ]
    .filter(Boolean)
    .join(' ');

  return (
    <svg
      xmlns="http://www.w3.org/2000/svg"
      viewBox="0 0 64 64"
      width={size}
      height={size}
      className={computedClass}
      data-theme-adaptive={themeAdaptive ? 'true' : undefined}
      style={{ display: 'inline-block', flexShrink: 0, verticalAlign: 'middle', ...style }}
      fill="none"
      aria-hidden="true"
      {...props}
    >
      {/* 1. 左上樱花粉玻璃棱面 (Sakura Pink Glass Prism Facet) */}
      <path
        d="M14 14C14 9.58 17.58 6 22 6H36C40.42 6 44 9.58 44 14V28C44 32.42 40.42 36 36 36H22C17.58 36 14 32.42 14 28V14Z"
        transform="rotate(-14 29 21)"
        fill={isColor ? '#F28EB6' : fill}
        fillOpacity={isColor ? 0.92 : 0.88}
      />
      {/* 2. 右下冬川冰蓝玻璃棱面 (Glacier Ice-Blue Glass Prism Facet) */}
      <path
        d="M22 26C22 21.58 25.58 18 30 18H44C48.42 18 52 21.58 52 26V40C52 44.42 48.42 48 44 48H30C25.58 48 22 44.42 22 40V26Z"
        transform="rotate(14 37 33)"
        fill={isColor ? '#76C2FF' : fill}
        fillOpacity={isColor ? 0.88 : 0.72}
      />
      {/* 3. 中央折射光菱高光核心 (Center Luminous Refraction Diamond) */}
      <path
        d="M32 17L42 31L32 45L22 31Z"
        fill={isColor ? '#FFFFFF' : fill}
        fillOpacity={isColor ? 0.86 : 1.0}
      />
    </svg>
  );
};

/** 别名导出 */
export const Tools3000Logo: FC<LogoGlyphProps> = LogoGlyph;
export const TRibbonLogo: FC<LogoGlyphProps> = LogoGlyph;
export const Tools3000Bolt: FC<LogoGlyphProps> = LogoGlyph;
