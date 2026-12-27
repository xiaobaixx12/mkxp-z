/*
 ** map_preload.rb.h
 **
 ** Built-in map asset cache and preloader for games based on Pokemon Essentials
 ** (written against v21.1). It does nothing in other games. It can be switched
 ** on and off while the game runs (F1 menu, or System.map_preload = true/false).
 */

#ifndef MAP_PRELOAD_RB_H
#define MAP_PRELOAD_RB_H

static const char *mapPreloadScript = R"MKXPRUBY(
module MkxpMapPreload
  TILESET_BUDGET  = 256 * 1024 * 1024
  AUTOTILE_BUDGET = 64 * 1024 * 1024

  @data      = { :tileset => {}, :autotile => {} }  # ordered: oldest first
  @bytes     = { :tileset => 0, :autotile => 0 }
  @owned     = {}                                   # bitmap id => [kind, name]
  @pins      = []
  @info      = {}
  @installed = false
  @disabled  = false
  @active    = false
  @startup_done = false

  class << self
    def enabled?
      System.map_preload?
    end

    # Called after every Graphics.update
    def tick
      install if !@installed && !@disabled && $scene
      return if !@installed
      on = enabled?
      return if on == @active
      @active = on
      if !on
        clear
      elsif defined?($game_map) && $game_map
        # Switched on during play
        @preload_requested = true
      end
    end

    def install
      return if !defined?(TilemapRenderer::TilesetBitmaps) ||
                !defined?(TilemapRenderer::AutotileBitmaps) || !defined?(Scene_Map)
      take_over_plugin
      TilemapRenderer::TilesetBitmaps.prepend(Tilesets)
      TilemapRenderer::AutotileBitmaps.prepend(Autotiles)
      TilemapRenderer.prepend(Renderer)
      Scene_Map.prepend(Scene)
      @installed = true
      @active = enabled?
    rescue StandardError => e
      @disabled = true
      System.puts("Built-in map preloading failed: #{e.class}: #{e.message}")
    end

    # The MapLagLogger plugin does the same job with no off switch. Emptying
    # its prepended modules makes those calls fall through to the game again.
    def take_over_plugin
      [:FRLGMapAssetCacheTilesets, :FRLGMapAssetCacheAutotiles,
       :FRLGMapAssetCacheRenderer, :FRLGMapPreloaderScene,
       :FRLGStartupPreloaderScene].each do |name|
        next if !Object.const_defined?(name)
        mod = Object.const_get(name)
        mod.instance_methods(false).each { |m| mod.send(:remove_method, m) }
        System.puts("Built-in map preloading replaces #{name}")
      end
    end

    def owned?(bitmap)
      @owned.key?(bitmap.object_id)
    end

    def acquire(kind, name)
      return nil if name.nil? || name.empty?
      entry = @data[kind].delete(name)
      if entry && entry[:bitmap].disposed?
        forget(kind, entry)
        @pins.delete([kind, name])   # the pinned copy is gone (soft reset)
        entry = nil
      end
      entry ||= load_entry(kind, name)
      @data[kind][name] = entry   # now the most recently used
      entry[:refs] += 1
      trim(kind)
      entry
    end

    def release(kind, name)
      entry = @data[kind][name]
      return if !entry
      entry[:refs] -= 1 if entry[:refs] > 0
      if entry[:refs] == 0 && !enabled?
        discard(kind, name)
      else
        trim(kind)
      end
    end

    def forget(kind, entry)
      @bytes[kind] -= entry[:bytes]
      @owned.delete(entry[:bitmap].object_id)
    end

    def discard(kind, name)
      entry = @data[kind].delete(name)
      return if !entry
      forget(kind, entry)
      entry[:bitmap].dispose if !entry[:bitmap].disposed?
    end

    def trim(kind)
      budget = (kind == :tileset) ? TILESET_BUDGET : AUTOTILE_BUDGET
      while @bytes[kind] > budget
        victim = @data[kind].find { |_, e| e[:refs] <= 0 }
        break if !victim
        discard(kind, victim[0])
      end
    end

    # Frees everything that no map is using
    def clear
      @pins.each do |kind, name|
        entry = @data[kind][name]
        entry[:refs] -= 1 if entry && entry[:refs] > 0
      end
      @pins.clear
      [:tileset, :autotile].each do |kind|
        @data[kind].keys.each { |n| discard(kind, n) if @data[kind][n][:refs] <= 0 }
      end
      @preload_requested = false
    end

    def load_entry(kind, name)
      folder = (kind == :tileset) ? "Graphics/Tilesets/" : "Graphics/Autotiles/"
      bmp = begin
        Bitmap.new(folder + name)
      rescue StandardError
        Bitmap.new(folder + name + ".png")
      end
      entry = { :refs => 0 }
      if kind == :tileset
        entry[:wrap] = false
        if bmp.respond_to?(:mega?) && bmp.mega?
          wrapped = TilemapRenderer::TilesetWrapper.wrapTileset(bmp)
          bmp.dispose if wrapped != bmp
          bmp = wrapped
          entry[:wrap] = true
        end
      else
        duration = TilemapRenderer::AUTOTILE_FRAME_DURATION
        duration = $~[1].to_i if name[/\[\s*(\d+?)\s*\]\s*$/]
        expanded = TilemapRenderer::AutotileExpander.expand(bmp)
        bmp.dispose if expanded != bmp
        bmp = expanded
        entry[:wrap] = bmp.height > TilemapRenderer::SOURCE_TILE_HEIGHT &&
                       bmp.height < TilemapRenderer::TILES_PER_AUTOTILE * TilemapRenderer::SOURCE_TILE_HEIGHT
        entry[:duration] = duration.to_f / 20
      end
      entry[:bitmap] = bmp
      entry[:bytes] = bmp.width * bmp.height * 4
      @bytes[kind] += entry[:bytes]
      @owned[bmp.object_id] = [kind, name]
      entry
    end

    # Names of the graphics a map needs
    def map_assets(map_id)
      return @info[map_id] if @info.key?(map_id)
      list = []
      begin
        path = sprintf("Data/Map%03d.rxdata", map_id)
        if $data_tilesets && FileTest.exist?(path)
          map = load_data(path)
          ts = $data_tilesets[map.tileset_id]
          if ts
            list << [:tileset, ts.tileset_name]
            autos = (ts.autotile_names || []).to_a
            if defined?(TilemapRenderer::EXTRA_AUTOTILES)
              extra = TilemapRenderer::EXTRA_AUTOTILES[map.tileset_id]
              (extra || []).each { |sub| autos += (sub || []).to_a }
            end
            autos.uniq.each { |f| list << [:autotile, f] }
          end
        end
      rescue StandardError
        list = []
      end
      list.reject! { |_, n| !n.is_a?(String) || n.empty? }
      @info[map_id] = list
    end

    def preload(kind, name, pin = false)
      return if !pin && @data[kind][name]
      return if !acquire(kind, name)
      if pin
        @pins << [kind, name]
      else
        release(kind, name)
      end
    rescue StandardError
      # A missing graphic is reported by the game itself when it is needed
    end

    def preload_neighbors(map_id)
      @preload_requested = false
      return if !defined?(MapFactoryHelper) || !MapFactoryHelper.hasConnections?(map_id)
      MapFactoryHelper.eachConnectionForMap(map_id) do |conn|
        other = (conn[0] == map_id) ? conn[3] : conn[0]
        next if !other || other == map_id
        map_assets(other).each { |kind, name| preload(kind, name) }
      end
    rescue StandardError => e
      System.puts("Map preloading: #{e.message}")
    end

    def preload_requested?
      @preload_requested
    end

    # Once per process: everything used by maps that connect to other maps
    def preload_at_startup
      return if @startup_done || !enabled? || !System.map_preload_at_startup?
      @startup_done = true
      return if !defined?(MapFactoryHelper)
      wanted = {}
      (MapFactoryHelper.getMapConnections || []).each_with_index do |conns, id|
        next if !conns || conns.empty?
        map_assets(id).each { |a| wanted[a] = true }
      end
      return if wanted.empty?
      bmp = Bitmap.new(Graphics.width, Graphics.height)
      bar = Sprite.new
      bar.z = 99999
      bar.bitmap = bmp
      last = 0
      wanted.keys.each_with_index do |(kind, name), i|
        if System.uptime - last >= 0.05
          draw_bar(bmp, i.to_f / wanted.size)
          Graphics.update
          last = System.uptime
          break if !enabled?
        end
        preload(kind, name, true)
      end
      bar.dispose
      bmp.dispose
    rescue StandardError => e
      System.puts("Map preloading: #{e.message}")
    end

    def draw_bar(bmp, fraction)
      w = bmp.width * 2 / 3
      x = (bmp.width - w) / 2
      y = bmp.height / 2 - 4
      bmp.fill_rect(0, 0, bmp.width, bmp.height, Color.new(0, 0, 0))
      bmp.fill_rect(x, y, w, 8, Color.new(48, 48, 48))
      bmp.fill_rect(x, y, (w * fraction).to_i, 8, Color.new(255, 255, 255))
    end
  end

  module Tilesets
    def add(filename)
      return super if !MkxpMapPreload.enabled? || nil_or_empty?(filename) || @bitmaps[filename]
      entry = MkxpMapPreload.acquire(:tileset, filename)
      return if !entry
      @bitmap_wraps[filename] = entry[:wrap]
      @bitmaps[filename] = entry[:bitmap]
      @load_counts[filename] = 1
      @changed = true
    end

    def remove(filename)
      bmp = !nil_or_empty?(filename) && @bitmaps[filename]
      # Decide by where the bitmap came from, the setting may have changed since
      return super if !bmp || !MkxpMapPreload.owned?(bmp) || @load_counts[filename] > 1
      @bitmaps.delete(filename)
      @bitmap_wraps.delete(filename)
      @load_counts.delete(filename)
      MkxpMapPreload.release(:tileset, filename)
    end
  end

  module Autotiles
    def add(filename)
      return super if !MkxpMapPreload.enabled? || nil_or_empty?(filename) || @bitmaps[filename]
      entry = MkxpMapPreload.acquire(:autotile, filename)
      return if !entry
      @frame_durations[filename] = entry[:duration]
      self[filename] = entry[:bitmap]
      @bitmap_wraps[filename] = entry[:wrap]
      # []= ran before the wrap flag was set, so count the frames again
      if entry[:wrap]
        frame_count(filename, true)
        set_current_frame(filename)
      end
      @load_counts[filename] = 1
    end

    def remove(filename)
      bmp = !nil_or_empty?(filename) && @bitmaps[filename]
      return super if !bmp || !MkxpMapPreload.owned?(bmp) || @load_counts[filename] > 1
      [@bitmaps, @bitmap_wraps, @load_counts, @frame_counts,
       @current_frames, @frame_durations].each { |h| h.delete(filename) }
      MkxpMapPreload.release(:autotile, filename)
    end
  end

  module Renderer
    def dispose
      return if disposed?
      # Keep cached bitmaps out of the game's own disposal
      [@tilesets, @autotiles].each do |set|
        set.bitmaps.keys.each do |name|
          next if !MkxpMapPreload.owned?(set.bitmaps[name])
          counts = set.instance_variable_get(:@load_counts)
          counts[name] = 1
          set.remove(name)
        end
      end
      super
    end
  end

  module Scene
    def main
      MkxpMapPreload.preload_at_startup
      super
    end

    def updateSpritesets(*args)
      result = super
      if MkxpMapPreload.enabled? && $game_map &&
         (@mkxp_preloaded != $game_map.map_id || MkxpMapPreload.preload_requested?)
        @mkxp_preloaded = $game_map.map_id
        MkxpMapPreload.preload_neighbors(@mkxp_preloaded)
      end
      result
    end
  end
end

# alias rather than prepend: games may alias Graphics.update themselves
class << Graphics
  alias_method :mkxp_preload_update, :update
  def update(*args)
    mkxp_preload_update(*args)
    MkxpMapPreload.tick
  end
end
)MKXPRUBY";

#endif // MAP_PRELOAD_RB_H
