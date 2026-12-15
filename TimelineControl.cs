using System;
using System.Globalization;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;

namespace KugouTimeline
{
    /// <summary>
    /// 歌曲时间轴：实时显示播放位置，悬停显示 .000 时间；
    /// 点击或拖动可选择目标时间并触发 SeekRequested（松开鼠标时触发一次）。
    /// </summary>
    public class TimelineControl : FrameworkElement
    {
        public event EventHandler<double> SeekRequested;

        private const double PadX = 2;
        private const double TrackTop = 36;
        private const double TrackHeight = 8;
        private const double ThumbRadius = 6.5;

        private double _durationMs;
        private double _positionMs;
        private double? _hoverMs;
        private double? _clickedMs;
        private bool _dragging;

        private static readonly Brush TrackBrush = Freeze(new SolidColorBrush(Color.FromRgb(0x26, 0x2C, 0x38)));
        private static readonly Brush ProgressBrush = CreateProgressBrush();
        private static readonly Brush ThumbBrush = Freeze(new SolidColorBrush(Color.FromRgb(0xF9, 0xFA, 0xFB)));
        private static readonly Pen ThumbPen = FreezePen(Color.FromRgb(0x34, 0xD3, 0x99), 2);
        private static readonly Pen HoverPen = FreezePen(Color.FromRgb(0x6B, 0x72, 0x80), 1);
        private static readonly Brush BubbleBrush = Freeze(new SolidColorBrush(Color.FromRgb(0x2B, 0x33, 0x42)));
        private static readonly Brush BubbleTextBrush = Freeze(new SolidColorBrush(Color.FromRgb(0xF3, 0xF5, 0xF7)));
        private static readonly Brush RangeTextBrush = Freeze(new SolidColorBrush(Color.FromRgb(0x6B, 0x72, 0x80)));
        private static readonly Pen ClickedPen = FreezePen(Color.FromRgb(0xFB, 0xBF, 0x24), 1.5);

        public double DurationMs
        {
            get { return _durationMs; }
            set
            {
                double v = Math.Max(0, value);
                if (Math.Abs(_durationMs - v) > 1e-9)
                {
                    _durationMs = v;
                    InvalidateVisual();
                }
            }
        }

        public double PositionMs
        {
            get { return _positionMs; }
            set
            {
                if (Math.Abs(_positionMs - value) > 1e-9)
                {
                    _positionMs = value;
                    InvalidateVisual();
                }
            }
        }

        public void Reset()
        {
            _durationMs = 0;
            _positionMs = 0;
            _hoverMs = null;
            _clickedMs = null;
            _dragging = false;
            InvalidateVisual();
        }

        public void CancelClickMarker()
        {
            _clickedMs = null;
            InvalidateVisual();
        }

        protected override void OnRender(DrawingContext dc)
        {
            double width = ActualWidth;
            double height = ActualHeight;
            if (width <= 0 || height <= 0) return;

            // 透明底用于命中测试
            dc.DrawRectangle(Brushes.Transparent, null, new Rect(0, 0, width, height));

            double trackLeft = PadX;
            double trackWidth = Math.Max(1, width - PadX * 2);

            dc.DrawRoundedRectangle(TrackBrush, null,
                new Rect(trackLeft, TrackTop, trackWidth, TrackHeight), TrackHeight / 2, TrackHeight / 2);

            double shownPosition = _dragging && _hoverMs.HasValue ? _hoverMs.Value : _positionMs;
            double ratio = _durationMs > 0 ? shownPosition / _durationMs : 0;
            if (ratio < 0) ratio = 0;
            if (ratio > 1) ratio = 1;

            if (ratio > 0)
            {
                double w = trackWidth * ratio;
                double r = Math.Min(TrackHeight / 2, w / 2);
                dc.DrawRoundedRectangle(ProgressBrush, null,
                    new Rect(trackLeft, TrackTop, w, TrackHeight), r, r);
            }

            // 点击位置标记
            if (_clickedMs.HasValue && _durationMs > 0)
            {
                double cx = trackLeft + trackWidth * Clamp01(_clickedMs.Value / _durationMs);
                dc.DrawLine(ClickedPen, new Point(cx, TrackTop - 7), new Point(cx, TrackTop + TrackHeight + 7));
            }

            // 播放位置滑块
            if (_durationMs > 0)
            {
                double tx = trackLeft + trackWidth * ratio;
                double ty = TrackTop + TrackHeight / 2;
                dc.DrawEllipse(ThumbBrush, ThumbPen, new Point(tx, ty), ThumbRadius, ThumbRadius);
            }

            // 悬停 / 拖动位置线与时间气泡
            if (_hoverMs.HasValue && _durationMs > 0)
            {
                double hx = trackLeft + trackWidth * Clamp01(_hoverMs.Value / _durationMs);
                dc.DrawLine(HoverPen, new Point(hx, TrackTop - 8), new Point(hx, TrackTop + TrackHeight + 4));

                string label = TimeFormat.FormatMs(_hoverMs.Value);
                double pixelsPerDip = VisualTreeHelper.GetDpi(this).PixelsPerDip;
                var text = new FormattedText(label, CultureInfo.InvariantCulture, FlowDirection.LeftToRight,
                    new Typeface(new FontFamily("Consolas"), FontStyles.Normal, FontWeights.Bold, FontStretches.Normal),
                    13, BubbleTextBrush, pixelsPerDip);

                double bubbleW = text.Width + 16;
                double bubbleH = 24;
                double bx = hx - bubbleW / 2;
                if (bx < 0) bx = 0;
                if (bx + bubbleW > width) bx = width - bubbleW;
                double by = 4;

                dc.DrawRoundedRectangle(BubbleBrush, null, new Rect(bx, by, bubbleW, bubbleH), 7, 7);
                dc.DrawText(text, new Point(bx + 8, by + (bubbleH - text.Height) / 2));
            }

            // 进度条两端时间范围：0:00.000 - 总时长.000
            {
                double pixelsPerDip = VisualTreeHelper.GetDpi(this).PixelsPerDip;
                var rangeTypeface = new Typeface(new FontFamily("Consolas"), FontStyles.Normal, FontWeights.Normal, FontStretches.Normal);
                var startText = new FormattedText("00:00.000", CultureInfo.InvariantCulture, FlowDirection.LeftToRight,
                    rangeTypeface, 10, RangeTextBrush, pixelsPerDip);
                string endLabel = _durationMs > 0 ? TimeFormat.FormatMs(_durationMs) : "00:00.000";
                var endText = new FormattedText(endLabel, CultureInfo.InvariantCulture, FlowDirection.LeftToRight,
                    rangeTypeface, 10, RangeTextBrush, pixelsPerDip);
                double labelY = TrackTop + TrackHeight + 6;
                dc.DrawText(startText, new Point(trackLeft, labelY));
                dc.DrawText(endText, new Point(width - PadX - endText.Width, labelY));
            }
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            if (_durationMs <= 0)
            {
                if (_hoverMs.HasValue)
                {
                    _hoverMs = null;
                    InvalidateVisual();
                }
                return;
            }
            _hoverMs = ComputeMs(e.GetPosition(this).X);
            InvalidateVisual();
        }

        protected override void OnMouseLeave(MouseEventArgs e)
        {
            base.OnMouseLeave(e);
            if (_dragging) return;
            if (_hoverMs.HasValue)
            {
                _hoverMs = null;
                InvalidateVisual();
            }
        }

        protected override void OnMouseLeftButtonDown(MouseButtonEventArgs e)
        {
            base.OnMouseLeftButtonDown(e);
            if (_durationMs <= 0) return;

            _dragging = true;
            _hoverMs = ComputeMs(e.GetPosition(this).X);
            InvalidateVisual();
            CaptureMouse();
            e.Handled = true;
        }

        protected override void OnMouseLeftButtonUp(MouseButtonEventArgs e)
        {
            base.OnMouseLeftButtonUp(e);
            if (!_dragging) return;
            if (_durationMs <= 0)
            {
                _dragging = false;
                if (IsMouseCaptured) ReleaseMouseCapture();
                return;
            }

            double ms = ComputeMs(e.GetPosition(this).X);
            _dragging = false;
            // 立即把进度位置设为目标值，避免松手瞬间先回显旧位置再跳到目标造成抽搐
            _positionMs = ms;
            _hoverMs = ms;
            _clickedMs = ms;
            InvalidateVisual();
            if (IsMouseCaptured) ReleaseMouseCapture();

            var handler = SeekRequested;
            if (handler != null) handler(this, ms);
            e.Handled = true;
        }

        protected override void OnLostMouseCapture(MouseEventArgs e)
        {
            base.OnLostMouseCapture(e);
            if (_dragging)
            {
                _dragging = false;
                InvalidateVisual();
            }
        }

        private double ComputeMs(double x)
        {
            double trackWidth = Math.Max(1, ActualWidth - PadX * 2);
            double ratio = Clamp01((x - PadX) / trackWidth);
            return ratio * _durationMs;
        }

        private static double Clamp01(double v)
        {
            if (v < 0) return 0;
            if (v > 1) return 1;
            return v;
        }

        private static Brush CreateProgressBrush()
        {
            var brush = new LinearGradientBrush();
            brush.StartPoint = new Point(0, 0);
            brush.EndPoint = new Point(1, 0);
            brush.GradientStops.Add(new GradientStop(Color.FromRgb(0x34, 0xD3, 0x99), 0));
            brush.GradientStops.Add(new GradientStop(Color.FromRgb(0x22, 0xD3, 0xEE), 1));
            brush.Freeze();
            return brush;
        }

        private static Brush Freeze(Brush brush)
        {
            brush.Freeze();
            return brush;
        }

        private static Pen FreezePen(Color color, double thickness)
        {
            var pen = new Pen(new SolidColorBrush(color), thickness);
            pen.Freeze();
            return pen;
        }
    }
}
