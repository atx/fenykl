<script lang="ts">
  // A 16x16 stroked glyph from inline path markup (our own drawings, never user input).
  let { paths }: { paths: string } = $props();
</script>

<svg class="i" viewBox="0 0 16 16" aria-hidden="true">{@html paths}</svg>
